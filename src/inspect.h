#pragma once

// Inspection layer: pull readable facts from a handset.
//
// Apple : usbmuxd (local TCP 27015) -> lockdownd 62078 -> GetValue.
//         Only unencrypted pairs are attempted; anything that needs a
//         trusted pairing simply reports that fact instead of guessing.
// Samsung: Windows Portable Devices (MTP), which already has a driver.

#include <map>
#include <string>
#include <vector>

struct Device;

struct InspectInfo {
    bool ok = false;
    std::wstring model;
    std::wstring vendor;
    std::wstring firmware;
    std::wstring serial;
    std::wstring storage;
    std::wstring battery;
    std::wstring activation;
    std::wstring source;
};

// `udid` is the USB serial seen by SetupAPI; used to pick the right usbmux entry.
InspectInfo InspectApple(const std::wstring& udid);

// `hint` is the friendly name; used to pick the matching MTP device.
InspectInfo InspectPortable(const std::wstring& hint);

// Write one CSV row per device. Entries already present in `cache` are reused
// instead of hitting the handset again; `dup` supplies the serial counts from
// the last batch run so the table can carry a duplicate flag.
std::size_t WriteInspectionCsv(const std::wstring& path, const std::vector<Device>& devices,
                               const std::map<std::wstring, InspectInfo>* cache = nullptr,
                               const std::map<std::wstring, int>* dup = nullptr);

// Local archive of every inspection run: %LOCALAPPDATA%\QuiddreFlash\history.csv
// Same serial turning up again on another handset is the clone/refurb signal,
// and only a log across sessions can show it.
struct HistoryEntry {
    int count = 0;
    std::wstring last;  // "YYYY-MM-DD HH:MM"
};

std::wstring ArchivePath();
std::size_t AppendArchive(const std::vector<Device>& devices,
                          const std::map<std::wstring, InspectInfo>& cache,
                          const std::map<std::wstring, int>& dup);
std::map<std::wstring, HistoryEntry> LoadHistory();

// Per-serial bookkeeping the trader fills in by hand: where it came from,
// what it cost. Keyed by serial so it survives across sessions.
struct LedgerEntry {
    std::wstring vendor;
    std::wstring price;
    std::wstring note;
    std::wstring when;  // "YYYY-MM-DD HH:MM"
};

std::wstring LedgerPath();
std::map<std::wstring, LedgerEntry> LoadLedger();
bool SaveLedgerEntry(const std::wstring& serial, const LedgerEntry& entry);

// Roll-up of ledger + archive, grouped by vendor.
struct VendorStat {
    int units = 0;
    int dupUnits = 0;
    int priced = 0;
    double priceSum = 0.0;
    std::wstring last;  // newest date seen for this vendor
};

struct LedgerSummary {
    std::map<std::wstring, VendorStat> vendors;  // key: vendor ("" => 未填供应商)
    int totalUnits = 0;
    int unmarked = 0;  // serials in the archive that never got a ledger row
};

LedgerSummary SummarizeLedger();
