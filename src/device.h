#pragma once

// Device discovery: raw USB nodes from SetupAPI, collapsed into handsets.

#include <string>
#include <vector>

struct UsbNode {
    unsigned vid = 0;
    unsigned pid = 0;
    std::wstring instanceId;
    std::wstring desc;        // SPDRP_DEVICEDESC
    std::wstring friendly;    // SPDRP_FRIENDLYNAME
    std::wstring location;    // SPDRP_LOCATION_INFORMATION
    std::wstring serial;
    bool childInterface = false;
};

struct Device {
    std::wstring platform;  // "Apple" | "Samsung"
    unsigned vid = 0;
    unsigned pid = 0;
    std::wstring mode;       // normal | recovery | dfu | download | unknown
    std::wstring modeLabel;
    std::wstring name;
    std::wstring model;
    std::wstring desc;
    std::wstring serial;
    std::wstring location;
    std::wstring instanceId;  // unique per physical port, survives cloned serials
    bool flashable = false;

    std::wstring key() const;
    std::vector<std::wstring> capabilities() const;
};

// One pass over the USB enumerator. Absent devices are excluded by DIGCF_PRESENT.
std::vector<UsbNode> EnumerateUsbNodes();

// Merge interface children into their parent node and classify.
std::vector<Device> ClassifyDevices(const std::vector<UsbNode>& nodes);

// Cheap fingerprint used to detect changes between polls.
std::wstring DeviceSignature(const std::vector<Device>& devices);
