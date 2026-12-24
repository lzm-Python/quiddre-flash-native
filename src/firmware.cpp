#include "firmware.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

namespace {

void AddModel(std::vector<std::wstring>& out, const std::wstring& m) {
    if (m.empty()) return;
    if (std::find(out.begin(), out.end(), m) == out.end()) out.push_back(m);
}

// Entry names carry the target model: AP_SM-S928B_....tar.md5, iPhone15,4_18.2_Restore.ipsw
void CollectModels(const std::vector<std::wstring>& entries, std::vector<std::wstring>& out) {
    for (const auto& e : entries) {
        std::size_t pos = 0;
        while ((pos = e.find(L"SM-", pos)) != std::wstring::npos) {
            std::size_t i = pos + 3, start = i;
            while (i < e.size() && i - start < 6 && iswalnum(e[i])) ++i;
            if (i - start >= 3) {
                std::wstring m = e.substr(pos, 3 + (i - start));
                for (auto& c : m) c = (wchar_t)towupper(c);
                AddModel(out, m);
            }
            pos = i;
        }

        for (const wchar_t* tag : {L"iPhone", L"iPad", L"iPod"}) {
            std::size_t p = e.find(tag);
            if (p == std::wstring::npos) continue;
            std::size_t i = p + wcslen(tag), start = i;
            while (i < e.size() && iswdigit(e[i])) ++i;
            if (i == start) continue;
            std::wstring m = e.substr(p, i - p);
            if (i < e.size() && e[i] == L',') {
                std::size_t j = i + 1, ds = j;
                while (j < e.size() && iswdigit(e[j])) ++j;
                if (j > ds) m += e.substr(i, j - i);
            }
            AddModel(out, m);
        }
    }
}

std::wstring Hex(const std::vector<unsigned char>& bytes) {
    std::wstring out;
    out.reserve(bytes.size() * 2);
    wchar_t buf[8];
    for (unsigned char b : bytes) {
        swprintf_s(buf, L"%02x", b);
        out += buf;
    }
    return out;
}

bool HashFile(const std::wstring& path, LPCWSTR alg, std::vector<unsigned char>& out) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, alg, nullptr, 0) != 0) return false;

    DWORD hashLen = 0, objLen = 0, cb = 0;
    if (BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &cb, 0) != 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return false;
    }
    // pcbResult above is the size of the result value, not the object size.
    BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0);
    std::vector<unsigned char> obj(objLen ? objLen : 512);

    BCRYPT_HASH_HANDLE hHash = nullptr;
    bool ok = BCryptCreateHash(hAlg, &hHash, obj.data(), (ULONG)obj.size(), nullptr, 0, 0) == 0;

    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (ok) BCryptDestroyHash(hHash);
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return false;
    }

    std::vector<unsigned char> buf(1 << 20);
    DWORD read = 0;
    while (ok) {
        if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &read, nullptr) || read == 0) break;
        if (BCryptHashData(hHash, buf.data(), read, 0) != 0) {
            ok = false;
            break;
        }
    }
    CloseHandle(h);

    out.assign(hashLen, 0);
    if (ok) ok = BCryptFinishHash(hHash, out.data(), hashLen, 0) == 0;
    if (hHash) BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}

std::wstring LowerExt(const std::wstring& path) {
    std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return {};
    std::wstring ext = path.substr(dot + 1);
    for (auto& c : ext) c = towlower(c);
    return ext;
}

bool EndsWith(const std::wstring& s, const std::wstring& tail) {
    if (s.size() < tail.size()) return false;
    return s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

// tar entries: 512-byte headers, octal size at 124..136.
void ReadTar(const std::wstring& path, FirmwareReport& rep) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    unsigned long long offset = 0;
    for (int guard = 0; guard < 256; ++guard) {
        unsigned char hdr[512];
        LARGE_INTEGER pos;
        pos.QuadPart = (LONGLONG)offset;
        SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
        DWORD got = 0;
        if (ReadFile(h, hdr, sizeof(hdr), &got, nullptr) == 0) break;
        if (got == 0 || hdr[0] == 0) break;

        std::string name((char*)hdr, 100);
        name = name.substr(0, name.find('\0'));

        std::string sizeText((char*)hdr + 124, 12);
        unsigned long long size = 0;
        for (char c : sizeText) {
            if (c < '0' || c > '7') break;
            size = size * 8 + (unsigned long long)(c - '0');
        }

        if (!name.empty()) {
            std::wstring w(name.begin(), name.end());
            rep.entries.push_back(w);
            if (EndsWith(w, L".tar") || EndsWith(w, L".md5") || EndsWith(w, L".bin") ||
                EndsWith(w, L".img") || EndsWith(w, L".lz4")) {
                rep.parts.push_back(w);
            }
        }
        offset += 512 + ((size + 511) / 512) * 512;
        if (offset > rep.size) break;
    }
    CloseHandle(h);
}

// zip entries: scan local file headers and keep the stored names.
void ReadZip(const std::wstring& path, FirmwareReport& rep) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    std::vector<unsigned char> buf((std::size_t)(rep.size < (64ull << 20) ? rep.size : (64ull << 20)));
    DWORD read = 0;
    ReadFile(h, buf.data(), (DWORD)buf.size(), &read, nullptr);
    CloseHandle(h);

    for (std::size_t i = 0; i + 30 < read; ++i) {
        if (buf[i] != 0x50 || buf[i + 1] != 0x4b || buf[i + 2] != 0x03 || buf[i + 3] != 0x04) continue;
        unsigned short nameLen = 0, extraLen = 0;
        std::memcpy(&nameLen, buf.data() + i + 26, 2);
        std::memcpy(&extraLen, buf.data() + i + 28, 2);
        if (nameLen == 0 || nameLen > 255 || i + 30 + nameLen > read) continue;
        std::string name((char*)buf.data() + i + 30, nameLen);
        if (name.find('\0') != std::string::npos) continue;
        std::wstring w(name.begin(), name.end());
        rep.entries.push_back(w);
        if (EndsWith(w, L".plist") || EndsWith(w, L".dmg") || EndsWith(w, L".img3") ||
            EndsWith(w, L".im4p")) {
            rep.parts.push_back(w);
        }
        i += 30 + nameLen + extraLen - 1;
    }
}

}  // namespace

FirmwareReport InspectFirmware(const std::wstring& path) {
    FirmwareReport rep;
    rep.path = path;

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        rep.verdict = L"文件不存在或不可读";
        return rep;
    }
    rep.size = ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;

    std::vector<unsigned char> sha, md5;
    if (HashFile(path, BCRYPT_SHA256_ALGORITHM, sha)) rep.sha256 = Hex(sha);
    if (HashFile(path, BCRYPT_MD5_ALGORITHM, md5)) rep.md5 = Hex(md5);

    std::wstring ext = LowerExt(path);
    bool isTar = ext == L"tar" || ext == L"md5" || EndsWith(path, L".tar.md5");

    if (isTar) {
        ReadTar(path, rep);
        rep.kind = L"Samsung 官方包";
    } else if (ext == L"zip" || ext == L"ipsw") {
        ReadZip(path, rep);
        rep.kind = ext == L"ipsw" ? L"Apple IPSW" : L"ZIP 压缩包";
    } else {
        rep.kind = L"未知";
    }

    // .tar.md5 carries its own digest in the trailing filename: check the base name.
    rep.md5State = L"无内置校验";
    if (EndsWith(path, L".tar.md5") || EndsWith(path, L".md5")) {
        rep.md5State = rep.md5.empty() ? L"无法计算" : L"已计算，请与官方值比对";
    }

    if (rep.kind == L"Apple IPSW") {
        bool manifest = false;
        for (const auto& e : rep.entries) {
            if (EndsWith(e, L"BuildManifest.plist")) manifest = true;
        }
        rep.verdict = manifest ? L"含 BuildManifest，可做签名比对"
                               : L"缺少 BuildManifest，不建议使用";
    } else if (rep.kind == L"Samsung 官方包") {
        int main = 0;
        for (const auto& e : rep.entries) {
            if (e.size() > 2 && e[0] == 'A' && e.find(L"AP") != std::wstring::npos) ++main;
            else if (e.size() > 2 && (e.compare(0, 2, L"BL") == 0 || e.compare(0, 2, L"CP") == 0 ||
                                      e.compare(0, 2, L"CSC") == 0)) ++main;
        }
        rep.verdict = main >= 3 ? L"AP / BL / CP / CSC 结构完整" : L"条目不足，可能是单包";
    } else {
        rep.verdict = L"无法识别的包";
    }

    CollectModels(rep.entries, rep.models);
    rep.ok = !rep.kind.empty() && rep.kind != L"未知";
    return rep;
}
