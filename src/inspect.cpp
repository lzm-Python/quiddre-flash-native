#include "inspect.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <portabledeviceapi.h>
#include <portabledevice.h>
#include <portabledevicetypes.h>

#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "device.h"

namespace {

constexpr unsigned short LOCKDOWN_PORT = 62078;

template <class T>
struct Cm {
    T* p = nullptr;
    Cm() = default;
    Cm(const Cm&) = delete;
    ~Cm() { reset(); }
    T** addr() { return &p; }
    T* operator->() const { return p; }
    bool ok() const { return p != nullptr; }
    void reset() {
        if (p) {
            p->Release();
            p = nullptr;
        }
    }
};

std::string Narrow(const std::wstring& s) {
    if (s.empty()) return {};
    int n = (int)s.size();
    std::string out((size_t)n * 2 + 2, '\0');
    int got = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), n, out.data(), (int)out.size(),
                                  nullptr, nullptr);
    out.resize(got > 0 ? (size_t)got : 0);
    return out;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = (int)s.size();
    std::wstring out((size_t)n + 1, L'\0');
    int got = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), n, out.data(), (int)out.size());
    out.resize(got > 0 ? (size_t)got : 0);
    return out;
}

std::string Unescape(std::string s) {
    struct Pair { const char* from; const char* to; };
    static const Pair kPairs[] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}, {"&quot;", "\""}};
    for (const auto& p : kPairs) {
        std::size_t at = 0;
        while ((at = s.find(p.from, at)) != std::string::npos) {
            s.replace(at, std::strlen(p.from), p.to);
            at += std::strlen(p.to);
        }
    }
    return s;
}

// Minimal plist reader: the shape usbmuxd and lockdownd actually send.
std::string PlistValue(const std::string& xml, const std::string& key) {
    std::string token = "<key>" + key + "</key>";
    std::size_t pos = xml.find(token);
    if (pos == std::string::npos) return {};
    pos += token.size();

    auto readTag = [&](const char* open, const char* close) -> std::string {
        std::size_t a = xml.find(open, pos);
        if (a == std::string::npos) return {};
        std::size_t limit = xml.find("<key>", pos);
        if (limit != std::string::npos && a > limit) return {};
        a += std::strlen(open);
        std::size_t b = xml.find(close, a);
        if (b == std::string::npos) return {};
        return Unescape(xml.substr(a, b - a));
    };

    std::string v = readTag("<string>", "</string>");
    if (!v.empty()) return v;
    return readTag("<integer>", "</integer>");
}

// ---- usbmuxd -------------------------------------------------------------

struct MuxHeader {
    uint32_t version;
    uint32_t type;
    uint32_t tag;
    uint32_t length;
};

constexpr uint32_t MUX_RESULT = 1;
constexpr uint32_t MUX_CONNECT = 2;
constexpr uint32_t MUX_LIST = 5;

bool MuxSend(SOCKET s, uint32_t type, const std::string& body) {
    MuxHeader h{1, type, 1, (uint32_t)(sizeof(MuxHeader) + body.size())};
    std::string packet(sizeof(MuxHeader), '\0');
    std::memcpy(packet.data(), &h, sizeof(h));
    packet += body;
    return send(s, packet.data(), (int)packet.size(), 0) == (int)packet.size();
}

std::string MuxRecv(SOCKET s) {
    MuxHeader h{};
    int got = recv(s, (char*)&h, sizeof(h), 0);
    if (got != (int)sizeof(h)) return {};
    if (h.length < sizeof(h) || h.length > 8u * 1024u * 1024u) return {};
    std::string body;
    body.resize(h.length - sizeof(h));
    std::size_t need = body.size(), at = 0;
    while (at < need) {
        int n = recv(s, body.data() + at, (int)(need - at), 0);
        if (n <= 0) return {};
        at += (std::size_t)n;
    }
    return body;
}

SOCKET MuxOpen(std::vector<std::pair<std::string, std::string>>& devices) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(27015);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    std::string body =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<plist version=\"1.0\"><dict>"
        "<key>MessageType</key><string>ListDevices</string>"
        "<key>ClientVersionString</key><string>QuiddreFlash</string>"
        "<key>ProgName</key><string>QuiddreFlash</string>"
        "</dict></plist>";
    if (!MuxSend(s, MUX_LIST, body)) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    std::string reply = MuxRecv(s);
    if (reply.empty()) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    std::size_t at = 0;
    while ((at = reply.find("<key>DeviceID</key>", at)) != std::string::npos) {
        std::string id = PlistValue(reply.substr(at), "DeviceID");
        std::string serial = PlistValue(reply.substr(at), "SerialNumber");
        if (!id.empty()) devices.emplace_back(id, serial);
        at += 18;
    }
    return s;
}

// Reads one lockdown key over an already bridged socket. Empty on refusal.
std::string LockdownGetValue(SOCKET s, const std::string& key) {
    std::string body =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<plist version=\"1.0\"><dict>"
        "<key>Label</key><string>QuiddreFlash</string>"
        "<key>Request</key><string>GetValue</string>"
        "<key>Key</key><string>" + key + "</string>"
        "</dict></plist>";
    if (send(s, body.data(), (int)body.size(), 0) != (int)body.size()) return {};

    std::string all;
    for (int i = 0; i < 4; ++i) {
        char buf[8192];
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        all.append(buf, (size_t)n);
        if (all.find("</plist>") != std::string::npos) break;
    }
    if (all.find("<key>Error</key>") != std::string::npos) return {};
    return PlistValue(all, "Value");
}

SOCKET MuxBridge(SOCKET mux, const std::string& deviceId) {
    std::string body =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<plist version=\"1.0\"><dict>"
        "<key>MessageType</key><string>Connect</string>"
        "<key>DeviceID</key><integer>" + deviceId + "</integer>"
        "<key>PortNumber</key><integer>" + std::to_string(LOCKDOWN_PORT) + "</integer>"
        "</dict></plist>";
    if (!MuxSend(mux, MUX_CONNECT, body)) return INVALID_SOCKET;
    std::string reply = MuxRecv(mux);
    if (reply.empty()) return INVALID_SOCKET;
    std::string result = PlistValue(reply, "Number");
    if (!result.empty() && result != "0") return INVALID_SOCKET;
    return mux;
}

}  // namespace

InspectInfo InspectApple(const std::wstring& udid) {
    InspectInfo info;
    info.source = L"usbmuxd";

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        info.source = L"Winsock 初始化失败";
        return info;
    }

    std::vector<std::pair<std::string, std::string>> devices;
    SOCKET mux = MuxOpen(devices);
    if (mux == INVALID_SOCKET) {
        info.source = L"未找到 usbmuxd（需安装 Apple 驱动）";
        WSACleanup();
        return info;
    }

    std::string target;
    std::string narrowUdid = Narrow(udid);
    for (const auto& d : devices) {
        if (!narrowUdid.empty() && d.second == narrowUdid) {
            target = d.first;
            break;
        }
    }
    if (target.empty() && !devices.empty()) target = devices.front().first;

    if (target.empty() || MuxBridge(mux, target) == INVALID_SOCKET) {
        info.source = L"usbmuxd 无可用设备";
        closesocket(mux);
        WSACleanup();
        return info;
    }

    std::vector<std::string> keys = {"ProductType", "ProductVersion", "BuildVersion",
                                     "HardwareModel", "SerialNumber", "UniqueDeviceID",
                                     "ActivationState", "RegionInfo"};
    std::vector<std::string> vals;
    vals.reserve(keys.size());
    for (const auto& k : keys) vals.push_back(LockdownGetValue(mux, k));
    closesocket(mux);
    WSACleanup();

    auto at = [&](std::size_t i) -> std::wstring { return Widen(vals[i]); };
    info.model = at(0);
    info.firmware = at(1);
    if (info.firmware.empty()) info.firmware = at(2);
    info.serial = at(4);
    if (info.serial.empty()) info.serial = at(5);
    info.activation = at(6);
    if (!at(3).empty()) info.vendor = at(3);

    info.ok = !info.firmware.empty() || !info.serial.empty();
    if (!info.ok) info.source = L"需先在手机上点「信任」";
    return info;
}

InspectInfo InspectPortable(const std::wstring& hint) {
    InspectInfo info;
    info.source = L"MTP";

    Cm<IPortableDeviceManager> mgr;
    if (FAILED(CoCreateInstance(CLSID_PortableDeviceManager, nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IPortableDeviceManager), (void**)mgr.addr()))) {
        info.source = L"WPD 不可用";
        return info;
    }

    DWORD count = 0;
    mgr->GetDevices(nullptr, &count);
    if (count == 0) {
        info.source = L"无 MTP 设备";
        return info;
    }
    std::vector<PWSTR> ids(count, nullptr);
    mgr->GetDevices(ids.data(), &count);

    std::wstring pick;
    for (DWORD i = 0; i < count; ++i) {
        if (!ids[i]) continue;
        DWORD len = 0;
        mgr->GetDeviceFriendlyName(ids[i], nullptr, &len);
        std::wstring name(len ? len : 64, L'\0');
        if (SUCCEEDED(mgr->GetDeviceFriendlyName(ids[i], name.data(), &len))) name.resize(len);
        if (pick.empty()) pick = ids[i];
        if (!hint.empty() && name.find(hint) != std::wstring::npos) {
            pick = ids[i];
            break;
        }
    }
    for (auto* p : ids) if (p) CoTaskMemFree(p);

    if (pick.empty()) {
        info.source = L"无 MTP 设备";
        return info;
    }

    Cm<IPortableDeviceValues> client;
    CoCreateInstance(CLSID_PortableDeviceValues, nullptr, CLSCTX_INPROC_SERVER,
                     __uuidof(IPortableDeviceValues), (void**)client.addr());
    if (client.ok()) {
        client->SetStringValue(WPD_CLIENT_NAME, L"QuiddreFlash");
        client->SetUnsignedIntegerValue(WPD_CLIENT_MAJOR_VERSION, 1);
        client->SetUnsignedIntegerValue(WPD_CLIENT_MINOR_VERSION, 0);
        client->SetUnsignedIntegerValue(WPD_CLIENT_REVISION, 0);
    }

    Cm<IPortableDevice> dev;
    if (FAILED(CoCreateInstance(CLSID_PortableDevice, nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IPortableDevice), (void**)dev.addr()))) {
        info.source = L"WPD 打开失败";
        return info;
    }
    if (FAILED(dev->Open(pick.c_str(), client.p))) {
        info.source = L"设备被其他程序占用";
        return info;
    }

    Cm<IPortableDeviceContent> content;
    Cm<IPortableDeviceProperties> props;
    if (FAILED(dev->Content(content.addr())) || FAILED(content->Properties(props.addr()))) {
        info.source = L"读不到设备属性";
        dev->Close();
        return info;
    }

    Cm<IPortableDeviceKeyCollection> keys;
    CoCreateInstance(CLSID_PortableDeviceKeyCollection, nullptr, CLSCTX_INPROC_SERVER,
                     __uuidof(IPortableDeviceKeyCollection), (void**)keys.addr());
    if (keys.ok()) {
        keys->Add(WPD_DEVICE_MODEL);
        keys->Add(WPD_DEVICE_MANUFACTURER);
        keys->Add(WPD_DEVICE_FIRMWARE_VERSION);
        keys->Add(WPD_DEVICE_SERIAL_NUMBER);
        keys->Add(WPD_DEVICE_POWER_LEVEL);
    }

    Cm<IPortableDeviceValues> values;
    if (keys.ok() && SUCCEEDED(props->GetValues(WPD_DEVICE_OBJECT_ID, keys.p, values.addr()))) {
        PWSTR s = nullptr;
        if (SUCCEEDED(values->GetStringValue(WPD_DEVICE_MODEL, &s))) {
            info.model = s;
            CoTaskMemFree(s);
            s = nullptr;
        }
        if (SUCCEEDED(values->GetStringValue(WPD_DEVICE_MANUFACTURER, &s))) {
            info.vendor = s;
            CoTaskMemFree(s);
            s = nullptr;
        }
        if (SUCCEEDED(values->GetStringValue(WPD_DEVICE_FIRMWARE_VERSION, &s))) {
            info.firmware = s;
            CoTaskMemFree(s);
            s = nullptr;
        }
        if (SUCCEEDED(values->GetStringValue(WPD_DEVICE_SERIAL_NUMBER, &s))) {
            info.serial = s;
            CoTaskMemFree(s);
            s = nullptr;
        }
        ULONG level = 0;
        if (SUCCEEDED(values->GetUnsignedIntegerValue(WPD_DEVICE_POWER_LEVEL, &level))) {
            info.battery = std::to_wstring(level) + L"%";
        }
    }

    dev->Close();
    info.ok = !info.model.empty() || !info.serial.empty();
    if (!info.ok) info.source = L"设备未开放属性读取";
    return info;
}

namespace {

std::wstring CsvEscape(const std::wstring& s) {
    if (s.find_first_of(L",\"\n") == std::wstring::npos) return s;
    std::wstring out = L"\"";
    for (wchar_t c : s) {
        if (c == L'"') out += L"\"\"";
        else out += c;
    }
    out += L"\"";
    return out;
}

}  // namespace

std::size_t WriteInspectionCsv(const std::wstring& path, const std::vector<Device>& devices,
                               const std::map<std::wstring, InspectInfo>* cache,
                               const std::map<std::wstring, int>* dup) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return 0;

    std::string head =
        "\xEF\xBB\xBF"
        "序号,平台,设备名称,模式,型号,序列号,固件,电量,激活状态,重复,供应商,收机价,VID,PID,数据来源\r\n";
    fwrite(head.data(), 1, head.size(), f);

    auto ledger = LoadLedger();

    std::size_t rows = 0;
    for (std::size_t i = 0; i < devices.size(); ++i) {
        const Device& d = devices[i];
        InspectInfo info;
        bool hit = false;
        if (cache) {
            auto it = cache->find(d.key());
            if (it != cache->end()) {
                info = it->second;
                hit = true;
            }
        }
        if (!hit) info = d.platform == L"Apple" ? InspectApple(d.serial) : InspectPortable(d.name);

        std::wstring serial = info.serial.empty() ? d.serial : info.serial;

        std::wstring dupFlag = L"-";
        if (dup && !serial.empty()) {
            auto it = dup->find(serial);
            if (it != dup->end() && it->second > 1) {
                dupFlag = L"重复 x" + std::to_wstring(it->second);
            }
        }

        std::wstring vendor = L"-";
        std::wstring price = L"-";
        auto lit = ledger.find(serial);
        if (lit != ledger.end()) {
            if (!lit->second.vendor.empty()) vendor = lit->second.vendor;
            if (!lit->second.price.empty()) price = lit->second.price;
        }

        std::wstring line;
        line += std::to_wstring(i + 1) + L",";
        line += CsvEscape(d.platform) + L",";
        line += CsvEscape(d.name) + L",";
        line += CsvEscape(d.modeLabel) + L",";
        line += CsvEscape(info.model.empty() ? d.model : info.model) + L",";
        line += CsvEscape(serial) + L",";
        line += CsvEscape(info.firmware) + L",";
        line += CsvEscape(info.battery) + L",";
        line += CsvEscape(info.activation) + L",";
        line += CsvEscape(dupFlag) + L",";
        line += CsvEscape(vendor) + L",";
        line += CsvEscape(price) + L",";
        wchar_t hex[32];
        swprintf_s(hex, L"%04X,%04X,", d.vid, d.pid);
        line += hex;
        line += CsvEscape(info.source) + L"\r\n";

        std::string utf8;
        int need = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), nullptr, 0,
                                       nullptr, nullptr);
        if (need > 0) {
            utf8.resize((size_t)need);
            WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), utf8.data(), need,
                                nullptr, nullptr);
            fwrite(utf8.data(), 1, utf8.size(), f);
        }
        ++rows;
    }
    fclose(f);
    return rows;
}

namespace {

std::string ToUtf8(const std::wstring& w) {
    std::string out;
    int need = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (need > 0) {
        out.resize((size_t)need);
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), out.data(), need, nullptr, nullptr);
    }
    return out;
}

std::wstring FromUtf8(const std::string& s) {
    std::wstring out;
    int need = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (need > 0) {
        out.resize((size_t)need);
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), need);
    }
    return out;
}

// Splits one CSV line, honouring the doubled quotes CsvEscape produces.
std::vector<std::wstring> SplitCsvLine(const std::wstring& line) {
    std::vector<std::wstring> out;
    std::wstring cur;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        wchar_t c = line[i];
        if (quoted) {
            if (c == L'"') {
                if (i + 1 < line.size() && line[i + 1] == L'"') {
                    cur += L'"';
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                cur += c;
            }
        } else if (c == L'"') {
            quoted = true;
        } else if (c == L',') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

}  // namespace

std::wstring ArchivePath() {
    wchar_t dir[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, dir)))
        return std::wstring();
    std::wstring folder = std::wstring(dir) + L"\\QuiddreFlash";
    CreateDirectoryW(folder.c_str(), nullptr);
    return folder + L"\\history.csv";
}

std::size_t AppendArchive(const std::vector<Device>& devices,
                          const std::map<std::wstring, InspectInfo>& cache,
                          const std::map<std::wstring, int>& dup) {
    std::wstring path = ArchivePath();
    if (path.empty()) return 0;

    bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), fresh ? L"wb" : L"ab") != 0 || !f) return 0;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t stamp[32];
    swprintf_s(stamp, L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);

    auto writeLine = [&](const std::wstring& line) {
        std::string utf8 = ToUtf8(line);
        fwrite(utf8.data(), 1, utf8.size(), f);
    };

    if (fresh) {
        writeLine(std::wstring(L"\xFEFF") +
                  L"时间,平台,型号,序列号,固件,电量,激活状态,重复,供应商,收机价,来源\r\n");
    }

    auto ledger = LoadLedger();

    std::size_t rows = 0;
    for (const Device& d : devices) {
        auto it = cache.find(d.key());
        if (it == cache.end()) continue;
        const InspectInfo& i = it->second;
        std::wstring serial = i.serial.empty() ? d.serial : i.serial;
        if (serial.empty()) continue;

        std::wstring dupText = L"-";
        auto dit = dup.find(serial);
        if (dit != dup.end() && dit->second > 1) dupText = L"x" + std::to_wstring(dit->second);

        std::wstring vendor = L"-";
        std::wstring price = L"-";
        auto lit = ledger.find(serial);
        if (lit != ledger.end()) {
            if (!lit->second.vendor.empty()) vendor = lit->second.vendor;
            if (!lit->second.price.empty()) price = lit->second.price;
        }

        std::wstring line;
        line += std::wstring(stamp) + L",";
        line += CsvEscape(d.platform) + L",";
        line += CsvEscape(i.model.empty() ? d.model : i.model) + L",";
        line += CsvEscape(serial) + L",";
        line += CsvEscape(i.firmware) + L",";
        line += CsvEscape(i.battery) + L",";
        line += CsvEscape(i.activation) + L",";
        line += CsvEscape(dupText) + L",";
        line += CsvEscape(vendor) + L",";
        line += CsvEscape(price) + L",";
        line += CsvEscape(i.source) + L"\r\n";
        writeLine(line);
        ++rows;
    }
    fclose(f);
    return rows;
}

std::wstring LedgerPath() {
    std::wstring archive = ArchivePath();
    if (archive.empty()) return std::wstring();
    std::wstring dir = archive.substr(0, archive.find_last_of(L'\\'));
    return dir + L"\\ledger.csv";
}

std::map<std::wstring, LedgerEntry> LoadLedger() {
    std::map<std::wstring, LedgerEntry> out;
    std::wstring path = LedgerPath();
    if (path.empty()) return out;

    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return out;
    std::string raw;
    char buf[4096];
    std::size_t got = 0;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) raw.append(buf, got);
    fclose(f);
    if (raw.empty()) return out;

    std::wstring text = FromUtf8(raw);
    if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);

    std::size_t pos = 0;
    bool header = true;
    while (pos < text.size()) {
        std::size_t e = text.find(L'\n', pos);
        std::wstring line = (e == std::wstring::npos) ? text.substr(pos) : text.substr(pos, e - pos);
        pos = (e == std::wstring::npos) ? text.size() : e + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty()) continue;
        if (header) {
            header = false;
            continue;
        }
        auto cols = SplitCsvLine(line);
        if (cols.size() < 5 || cols[0].empty()) continue;
        LedgerEntry e2;
        e2.vendor = cols[1];
        e2.price = cols[2];
        e2.note = cols[3];
        e2.when = cols[4];
        out[cols[0]] = e2;
    }
    return out;
}

bool SaveLedgerEntry(const std::wstring& serial, const LedgerEntry& entry) {
    if (serial.empty()) return false;
    std::wstring path = LedgerPath();
    if (path.empty()) return false;

    auto all = LoadLedger();
    all[serial] = entry;

    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    auto writeLine = [&](const std::wstring& line) {
        std::string utf8 = ToUtf8(line);
        fwrite(utf8.data(), 1, utf8.size(), f);
    };
    writeLine(std::wstring(L"\xFEFF") + L"序列号,供应商,收机价,备注,更新时间\r\n");
    for (const auto& kv : all) {
        std::wstring line;
        line += CsvEscape(kv.first) + L",";
        line += CsvEscape(kv.second.vendor) + L",";
        line += CsvEscape(kv.second.price) + L",";
        line += CsvEscape(kv.second.note) + L",";
        line += CsvEscape(kv.second.when) + L"\r\n";
        writeLine(line);
    }
    fclose(f);
    return true;
}

LedgerSummary SummarizeLedger() {
    LedgerSummary sum;
    auto ledger = LoadLedger();
    auto history = LoadHistory();

    for (const auto& kv : ledger) {
        const LedgerEntry& e = kv.second;
        VendorStat& st = sum.vendors[e.vendor];
        st.units += 1;

        auto hit = history.find(kv.first);
        if (hit != history.end() && hit->second.count > 1) st.dupUnits += 1;

        if (!e.price.empty()) {
            wchar_t* end = nullptr;
            double v = wcstod(e.price.c_str(), &end);
            if (end && end != e.price.c_str()) {
                st.priceSum += v;
                st.priced += 1;
            }
        }

        std::wstring when = e.when;
        if (hit != history.end() && hit->second.last > when) when = hit->second.last;
        if (when > st.last) st.last = when;

        sum.totalUnits += 1;
    }

    for (const auto& kv : history) {
        if (ledger.find(kv.first) == ledger.end()) sum.unmarked += 1;
    }
    return sum;
}

std::map<std::wstring, HistoryEntry> LoadHistory() {
    std::map<std::wstring, HistoryEntry> out;
    std::wstring path = ArchivePath();
    if (path.empty()) return out;

    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return out;
    std::string raw;
    char buf[4096];
    std::size_t got = 0;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) raw.append(buf, got);
    fclose(f);
    if (raw.empty()) return out;

    std::wstring text = FromUtf8(raw);
    if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);

    std::size_t pos = 0;
    bool header = true;
    while (pos < text.size()) {
        std::size_t e = text.find(L'\n', pos);
        std::wstring line = (e == std::wstring::npos) ? text.substr(pos) : text.substr(pos, e - pos);
        pos = (e == std::wstring::npos) ? text.size() : e + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty()) continue;
        if (header) {
            header = false;
            continue;
        }

        auto cols = SplitCsvLine(line);
        if (cols.size() < 4 || cols[3].empty()) continue;
        HistoryEntry& ent = out[cols[3]];
        ent.count += 1;
        if (cols[0] > ent.last) ent.last = cols[0];
    }
    return out;
}
