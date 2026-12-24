#include "device.h"

#include <windows.h>

#include <setupapi.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <map>
#include <utility>

namespace {

constexpr unsigned VID_APPLE = 0x05AC;
constexpr unsigned VID_SAMSUNG = 0x04E8;

struct PidEntry {
    unsigned pid;
    const wchar_t* mode;
};

const PidEntry APPLE_PIDS[] = {
    {0x1227, L"dfu"},       {0x1222, L"dfu"},       {0x1280, L"recovery"},
    {0x1281, L"recovery"},  {0x1282, L"recovery"},  {0x1283, L"recovery"},
    {0x12A0, L"normal"},    {0x12A1, L"normal"},    {0x12A2, L"normal"},
    {0x12A3, L"normal"},    {0x12A8, L"normal"},    {0x12AB, L"normal"},
    {0x12AC, L"normal"},    {0x1338, L"normal"},
};

const PidEntry SAMSUNG_PIDS[] = {
    {0x685D, L"download"},  {0x685B, L"download"},  {0x685C, L"download"},
    {0x6860, L"normal"},    {0x6861, L"normal"},    {0x6862, L"normal"},
    {0x6865, L"normal"},    {0x6866, L"normal"},    {0x681C, L"normal"},
    {0x681D, L"normal"},
};

template <size_t N>
const wchar_t* LookupPid(const PidEntry (&table)[N], unsigned pid) {
    for (size_t i = 0; i < N; ++i) {
        if (table[i].pid == pid) return table[i].mode;
    }
    return nullptr;
}

bool Contains(const std::wstring& hay, const wchar_t* needle) {
    return hay.find(needle) != std::wstring::npos;
}

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// "USB\\VID_05AC&PID_12A8\\SERIAL" -> vid/pid/serial
void ParseInstanceId(const std::wstring& id, UsbNode& node) {
    const wchar_t* v = wcsstr(id.c_str(), L"VID_");
    const wchar_t* p = wcsstr(id.c_str(), L"PID_");
    if (v && v[4]) node.vid = (unsigned)wcstoul(v + 4, nullptr, 16);
    if (p && p[4]) node.pid = (unsigned)wcstoul(p + 4, nullptr, 16);

    node.childInterface = Contains(id, L"&MI_");

    size_t slash = id.rfind(L'\\');
    if (slash != std::wstring::npos) node.serial = id.substr(slash + 1);
}

// Composite roots expose port paths like "6&2A1B3C4D&0&0000" instead of a serial.
std::wstring CleanSerial(const std::wstring& raw) {
    if (raw.empty()) return L"";
    size_t amp = raw.find(L'&');
    if (amp == std::wstring::npos) return raw;

    std::wstring head = raw.substr(0, amp);
    bool hasLetter = false;
    for (wchar_t c : head) {
        if (iswalpha(c)) {
            hasLetter = true;
            break;
        }
    }
    return hasLetter ? raw : L"";
}

std::wstring ReadProperty(HDEVINFO set, SP_DEVINFO_DATA& info, DWORD prop) {
    wchar_t buf[512] = {};
    DWORD type = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, &info, prop, &type, (PBYTE)buf,
                                           sizeof(buf), nullptr)) {
        return L"";
    }
    return buf;
}

std::wstring AppleMode(const UsbNode& node) {
    if (const wchar_t* m = LookupPid(APPLE_PIDS, node.pid)) return m;

    std::wstring text = Lower(node.desc + L" " + node.friendly);
    if (Contains(text, L"dfu")) return L"dfu";
    if (Contains(text, L"recovery")) return L"recovery";
    if (Contains(text, L"iphone") || Contains(text, L"ipad") || Contains(text, L"ipod"))
        return L"normal";
    return L"unknown";
}

std::wstring SamsungMode(const UsbNode& node) {
    if (const wchar_t* m = LookupPid(SAMSUNG_PIDS, node.pid)) return m;

    std::wstring text = Lower(node.desc + L" " + node.friendly);
    if (Contains(text, L"download") || Contains(text, L"odin")) return L"download";
    if (Contains(text, L"recovery")) return L"recovery";
    if (Contains(text, L"mtp") || Contains(text, L"modem") || Contains(text, L"composite"))
        return L"normal";
    return L"unknown";
}

std::wstring AppleName(const UsbNode& node) {
    std::wstring text = Lower(node.friendly + L" " + node.desc);
    if (Contains(text, L"iphone")) return L"iPhone";
    if (Contains(text, L"ipad")) return L"iPad";
    if (Contains(text, L"ipod")) return L"iPod";
    return L"Apple 设备";
}

// Scan for "SM-" followed by 3..6 alphanumerics.
std::wstring ModelFromText(const std::wstring& text) {
    size_t pos = 0;
    while ((pos = text.find(L"SM-", pos)) != std::wstring::npos) {
        size_t i = pos + 3;
        size_t start = i;
        while (i < text.size() && i - start < 6 && iswalnum(text[i])) ++i;
        size_t len = i - start;
        if (len >= 3) {
            std::wstring model = text.substr(pos, 3 + len);
            for (auto& c : model) c = (wchar_t)towupper(c);
            return model;
        }
        pos += 3;
    }
    return L"";
}

std::wstring SamsungName(const UsbNode& node, const std::wstring& model) {
    if (!model.empty()) return model;
    std::wstring label = node.friendly.empty() ? node.desc : node.friendly;
    if (label.size() >= 3 && _wcsnicmp(label.c_str(), L"SM-", 3) == 0) {
        for (auto& c : label) c = (wchar_t)towupper(c);
        return label;
    }
    return L"Samsung 设备";
}

// Two handsets may report the same serial (refurbs, cloned boards), so the
// instance path is what keeps them apart. This maps an interface child back to
// its parent: USB\VID_x&PID_y&MI_00\PORT -> USB\VID_x&PID_y\PORT
std::wstring ParentKey(const std::wstring& id) {
    size_t mi = id.find(L"&MI_");
    if (mi == std::wstring::npos) return id;
    size_t slash = id.find(L'\\', mi);
    if (slash == std::wstring::npos) return id;
    return id.substr(0, mi) + id.substr(slash);
}

std::vector<UsbNode> Representatives(const std::vector<UsbNode>& nodes) {
    std::map<std::wstring, UsbNode> picked;

    for (const auto& node : nodes) {
        if (node.vid != VID_APPLE && node.vid != VID_SAMSUNG) continue;
        std::wstring k = ParentKey(node.instanceId);
        auto it = picked.find(k);
        if (it == picked.end()) {
            picked[k] = node;
        } else if (it->second.childInterface && !node.childInterface) {
            it->second = node;  // prefer the parent row
        }
    }

    std::vector<UsbNode> parents;
    parents.reserve(picked.size());
    for (auto& kv : picked) parents.push_back(kv.second);
    return parents;
}

}  // namespace

std::wstring Device::key() const {
    const std::wstring& tail = instanceId.empty() ? serial : instanceId;
    wchar_t buf[32];
    swprintf_s(buf, L"%04x:%04x:", vid, pid);
    return buf + tail;
}

std::vector<std::wstring> Device::capabilities() const {
    if (mode == L"dfu") return {L"刷机", L"退出 DFU"};
    if (mode == L"recovery") return {L"刷机", L"退出恢复模式"};
    if (mode == L"download") return {L"刷机", L"读取分区表"};
    if (mode == L"normal" && vid == VID_APPLE) return {L"读取信息", L"整机备份", L"刷机（需联网签名）"};
    if (mode == L"normal" && vid == VID_SAMSUNG) return {L"读取信息", L"文件传输", L"备份"};
    return {L"读取信息"};
}

std::vector<UsbNode> EnumerateUsbNodes() {
    std::vector<UsbNode> out;

    HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr,
                                        DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) return out;

    SP_DEVINFO_DATA info = {};
    info.cbSize = sizeof(info);

    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &info); ++i) {
        wchar_t id[512] = {};
        if (!SetupDiGetDeviceInstanceIdW(set, &info, id, _countof(id), nullptr)) continue;

        UsbNode node;
        node.instanceId = id;
        ParseInstanceId(node.instanceId, node);

        node.desc = ReadProperty(set, info, SPDRP_DEVICEDESC);
        node.friendly = ReadProperty(set, info, SPDRP_FRIENDLYNAME);
        node.location = ReadProperty(set, info, SPDRP_LOCATION_INFORMATION);

        if (node.friendly.empty()) node.friendly = node.desc;
        node.serial = CleanSerial(node.serial);

        out.push_back(std::move(node));
    }

    SetupDiDestroyDeviceInfoList(set);
    return out;
}

std::vector<Device> ClassifyDevices(const std::vector<UsbNode>& nodes) {
    std::vector<Device> devices;
    std::map<std::wstring, const UsbNode*> seen;

    for (const auto& node : Representatives(nodes)) {
        std::wstring ident = node.instanceId.empty() ? node.serial : node.instanceId;
        wchar_t buf[32];
        swprintf_s(buf, L"%04x:%04x:", node.vid, node.pid);
        std::wstring k = buf + ident;
        if (!seen.count(k)) seen[k] = &node;
    }

    for (const auto& [k, node] : seen) {
        Device d;
        d.vid = node->vid;
        d.pid = node->pid;
        d.desc = node->desc;
        d.serial = node->serial.empty() ? L"未暴露" : node->serial;
        d.location = node->location;
        d.instanceId = node->instanceId;

        if (node->vid == VID_APPLE) {
            d.platform = L"Apple";
            d.mode = AppleMode(*node);
            d.name = AppleName(*node);
        } else {
            d.platform = L"Samsung";
            d.mode = SamsungMode(*node);
            d.model = ModelFromText(node->friendly + L" " + node->desc);
            d.name = SamsungName(*node, d.model);
        }

        if (d.mode == L"normal") d.modeLabel = L"正常模式";
        else if (d.mode == L"recovery") d.modeLabel = L"恢复模式";
        else if (d.mode == L"dfu") d.modeLabel = L"DFU 模式";
        else if (d.mode == L"download") d.modeLabel = L"Download 模式";
        else d.modeLabel = L"未知模式";

        d.flashable = (d.mode == L"dfu" || d.mode == L"recovery" || d.mode == L"download");
        devices.push_back(std::move(d));
    }

    std::stable_sort(devices.begin(), devices.end(), [](const Device& a, const Device& b) {
        auto rank = [](const Device& d) { return d.platform == L"Apple" ? 0 : 1; };
        if (rank(a) != rank(b)) return rank(a) < rank(b);
        return a.serial < b.serial;
    });

    return devices;
}

std::wstring DeviceSignature(const std::vector<Device>& devices) {
    std::wstring sig;
    for (const auto& d : devices) {
        sig += d.key() + L"|" + d.mode + L"|" + d.desc + L"|" + d.location + L"\n";
    }
    return sig;
}
