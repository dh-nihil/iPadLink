#include "parsec_vdd.hpp"
#include "logger.hpp"

#include <setupapi.h>
#include <cfgmgr32.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace ipadlink::win {

namespace {

constexpr const char* kTag = "vdd";

// Parsec VDD official constants (nomi-san/parsec-vdd).
constexpr const char* kVddDisplayName = "ParsecVDA";
constexpr const char* kVddHardwareId = "Root\\Parsec\\VDA";
constexpr GUID kVddAdapterGuid = {
    0x00b41627, 0x04c4, 0x429e, {0xa2, 0x6e, 0x02, 0x65, 0xcf, 0x50, 0xc8, 0xfa}
};
constexpr GUID kVddClassGuid = {
    0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}
};

constexpr DWORD kVddIoctlAdd = 0x0022e004;
constexpr DWORD kVddIoctlRemove = 0x0022a008;
constexpr DWORD kVddIoctlUpdate = 0x0022a00c;
constexpr DWORD kVddIoctlVersion = 0x0022e010;
constexpr DWORD kVddIoctlSetRenderAdapter = 0x0022a014;

}  // namespace

ParsecVdd::~ParsecVdd() {
    close();
}

VddDeviceStatus ParsecVdd::queryStatus() {
    VddDeviceStatus status = VddDeviceStatus::NotInstalled;
    HDEVINFO devInfo = SetupDiGetClassDevsA(&kVddClassGuid, nullptr, nullptr, DIGCF_PRESENT);
    if (devInfo == INVALID_HANDLE_VALUE) {
        return VddDeviceStatus::Inaccessible;
    }

    SP_DEVINFO_DATA devInfoData{};
    devInfoData.cbSize = sizeof(devInfoData);
    bool found = false;

    for (DWORD idx = 0; SetupDiEnumDeviceInfo(devInfo, idx, &devInfoData); ++idx) {
        DWORD reqSize = 0;
        SetupDiGetDeviceRegistryPropertyA(devInfo, &devInfoData, SPDRP_HARDWAREID,
                                          nullptr, nullptr, 0, &reqSize);
        if (reqSize == 0) {
            continue;
        }
        std::string buf(reqSize + 2, '\0');
        DWORD dataType = 0;
        if (!SetupDiGetDeviceRegistryPropertyA(devInfo, &devInfoData, SPDRP_HARDWAREID,
                                               &dataType, reinterpret_cast<PBYTE>(buf.data()),
                                               reqSize, &reqSize)) {
            continue;
        }
        if (dataType != REG_SZ && dataType != REG_MULTI_SZ) {
            continue;
        }

        const char* p = buf.c_str();
        const char* end = buf.c_str() + reqSize;
        while (p < end && *p != '\0') {
            if (_stricmp(p, kVddHardwareId) == 0) {
                found = true;
                break;
            }
            p += std::strlen(p) + 1;
        }
        if (!found) {
            continue;
        }

        ULONG devStatus = 0;
        ULONG problem = 0;
        if (CM_Get_DevNode_Status(&devStatus, &problem, devInfoData.DevInst, 0) != CR_SUCCESS) {
            status = VddDeviceStatus::NotInstalled;
        } else if ((devStatus & (DN_DRIVER_LOADED | DN_STARTED)) != 0) {
            status = VddDeviceStatus::Ok;
        } else if ((devStatus & DN_HAS_PROBLEM) != 0) {
            switch (problem) {
                case CM_PROB_NEED_RESTART:     status = VddDeviceStatus::RestartRequired; break;
                case CM_PROB_DISABLED:
                case CM_PROB_HARDWARE_DISABLED: status = VddDeviceStatus::Disabled; break;
                case CM_PROB_DISABLED_SERVICE: status = VddDeviceStatus::DisabledService; break;
                case CM_PROB_FAILED_POST_START: status = VddDeviceStatus::DriverError; break;
                default:                       status = VddDeviceStatus::UnknownProblem; break;
            }
        } else {
            status = VddDeviceStatus::Unknown;
        }
        break;
    }

    SetupDiDestroyDeviceInfoList(devInfo);
    return found ? status : VddDeviceStatus::NotInstalled;
}

std::string ParsecVdd::statusToString(VddDeviceStatus status) {
    switch (status) {
        case VddDeviceStatus::Ok:              return "OK";
        case VddDeviceStatus::Inaccessible:    return "Inaccessible";
        case VddDeviceStatus::Unknown:         return "Unknown";
        case VddDeviceStatus::UnknownProblem:  return "Unknown Problem";
        case VddDeviceStatus::Disabled:        return "Disabled";
        case VddDeviceStatus::DriverError:     return "Driver Error";
        case VddDeviceStatus::RestartRequired: return "Restart Required";
        case VddDeviceStatus::DisabledService: return "Service Disabled";
        case VddDeviceStatus::NotInstalled:    return "Not Installed";
    }
    return "Unknown";
}

bool ParsecVdd::open() {
    if (handle_ != INVALID_HANDLE_VALUE) {
        return true;
    }

    HDEVINFO devInfo = SetupDiGetClassDevsA(&kVddAdapterGuid, nullptr, nullptr,
                                            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE) {
        IL_LOG_WARN(kTag, "Parsec VDD device interface not found.");
        return false;
    }

    SP_DEVICE_INTERFACE_DATA ifData{};
    ifData.cbSize = sizeof(ifData);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(devInfo, nullptr, &kVddAdapterGuid, i, &ifData); ++i) {
        DWORD detailSize = 0;
        SetupDiGetDeviceInterfaceDetailA(devInfo, &ifData, nullptr, 0, &detailSize, nullptr);
        if (detailSize == 0) {
            continue;
        }
        std::string mem(detailSize, '\0');
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_A*>(mem.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (SetupDiGetDeviceInterfaceDetailA(devInfo, &ifData, detail, detailSize, &detailSize, nullptr)) {
            HANDLE h = CreateFileA(
                detail->DevicePath,
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED | FILE_FLAG_WRITE_THROUGH,
                nullptr);
            if (h != INVALID_HANDLE_VALUE && h != nullptr) {
                handle_ = h;
                break;
            }
        }
    }

    SetupDiDestroyDeviceInfoList(devInfo);
    if (handle_ == INVALID_HANDLE_VALUE) {
        IL_LOG_WARN(kTag, "Failed to open Parsec VDD handle.");
        return false;
    }

    IL_LOG_INFO(kTag, "Opened Parsec VDD handle (minor version " + std::to_string(driverMinorVersion()) + ").");
    return true;
}

void ParsecVdd::close() {
    removeDisplay();
    stopHeartbeat();
    if (handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }
}

DWORD ParsecVdd::ioctl(DWORD code, const void* inData, size_t inSize) const {
    if (handle_ == INVALID_HANDLE_VALUE) {
        return static_cast<DWORD>(-1);
    }
    BYTE inBuf[32]{};
    if (inData != nullptr && inSize > 0) {
        std::memcpy(inBuf, inData, std::min(inSize, sizeof(inBuf)));
    }
    DWORD outBuf = 0;
    DWORD transferred = 0;
    OVERLAPPED ov{};
    ov.hEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (!ov.hEvent) {
        return static_cast<DWORD>(-1);
    }

    BOOL ok = DeviceIoControl(handle_, code, inBuf, sizeof(inBuf), &outBuf, sizeof(outBuf), nullptr, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        GetOverlappedResult(handle_, &ov, &transferred, TRUE);
    } else if (!ok) {
        CloseHandle(ov.hEvent);
        return static_cast<DWORD>(-1);
    }
    CloseHandle(ov.hEvent);
    return outBuf;
}

int ParsecVdd::driverMinorVersion() const {
    return static_cast<int>(ioctl(kVddIoctlVersion, nullptr, 0));
}

bool ParsecVdd::setRenderAdapter(LUID luid) {
    if (handle_ == INVALID_HANDLE_VALUE) {
        return false;
    }
    BYTE in[9]{};  // byte 0 stays 0 per Parsec VDD spec
    std::memcpy(in + 1, &luid, sizeof(LUID));
    DWORD res = ioctl(kVddIoctlSetRenderAdapter, in, sizeof(in));
    return res == 0;
}

bool ParsecVdd::pinToAmdOrPrimaryAdapter() {
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return false;
    }

    LUID chosen{};
    bool foundAmd = false;
    bool foundAny = false;
    std::wstring chosenName;

    for (UINT i = 0;; ++i) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) {
            continue;
        }
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
            continue;
        }
        if (!foundAny) {
            chosen = desc.AdapterLuid;
            chosenName = desc.Description;
            foundAny = true;
        }
        // Prefer discrete AMD GPU (e.g., RX 9060 XT, VendorId 0x1002).
        if (desc.VendorId == 0x1002) {
            chosen = desc.AdapterLuid;
            chosenName = desc.Description;
            foundAmd = true;
            break;
        }
    }

    if (!foundAny) {
        return false;
    }

    const bool ok = setRenderAdapter(chosen);
    std::string narrow(chosenName.begin(), chosenName.end());
    if (ok) {
        IL_LOG_INFO(kTag, std::string("Pinned Parsec VDD render adapter to ") + (foundAmd ? "AMD GPU: " : "GPU: ") + narrow);
    } else {
        IL_LOG_WARN(kTag, "VDD_IOCTL_SET_RENDER_ADAPTER not supported or returned error.");
    }
    return ok;
}

void ParsecVdd::startHeartbeat() {
    if (heartbeatRunning_.exchange(true)) {
        return;
    }
    heartbeatThread_ = std::thread([this]() {
        while (heartbeatRunning_.load()) {
            if (handle_ != INVALID_HANDLE_VALUE) {
                ioctl(kVddIoctlUpdate, nullptr, 0);
            }
            for (int i = 0; i < 8 && heartbeatRunning_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    });
}

void ParsecVdd::stopHeartbeat() {
    if (!heartbeatRunning_.exchange(false)) {
        return;
    }
    if (heartbeatThread_.joinable()) {
        heartbeatThread_.join();
    }
}

std::wstring ParsecVdd::findVddDeviceName() const {
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) == 0) {
            continue;
        }
        std::wstring devStr(dd.DeviceString);
        std::wstring monName;
        DISPLAY_DEVICEW mon{};
        mon.cb = sizeof(mon);
        if (EnumDisplayDevicesW(dd.DeviceName, 0, &mon, 0)) {
            monName = mon.DeviceString;
        }
        if (devStr.find(L"Parsec") != std::wstring::npos ||
            monName.find(L"Parsec") != std::wstring::npos ||
            std::wstring(dd.DeviceID).find(L"PSCCDD0") != std::wstring::npos) {
            return dd.DeviceName;
        }
    }
    return {};
}

bool ParsecVdd::queryDisplayRect(const std::wstring& deviceName, RECT& outRect,
                                 uint32_t& outW, uint32_t& outH, uint32_t& outHz) const {
    if (deviceName.empty()) {
        return false;
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &dm)) {
        return false;
    }
    outRect.left = dm.dmPosition.x;
    outRect.top = dm.dmPosition.y;
    outRect.right = dm.dmPosition.x + static_cast<LONG>(dm.dmPelsWidth);
    outRect.bottom = dm.dmPosition.y + static_cast<LONG>(dm.dmPelsHeight);
    outW = dm.dmPelsWidth;
    outH = dm.dmPelsHeight;
    outHz = dm.dmDisplayFrequency;
    return true;
}

bool ParsecVdd::addDisplay(uint32_t width, uint32_t height, uint32_t refreshHz, OrientationLock orientation) {
    if (!open()) {
        return false;
    }
    if (displayIndex_ >= 0) {
        return configureDisplayMode(width, height, refreshHz, orientation);
    }

    pinToAmdOrPrimaryAdapter();

    DWORD res = ioctl(kVddIoctlAdd, nullptr, 0);
    if (res == static_cast<DWORD>(-1)) {
        IL_LOG_ERROR(kTag, "VDD_IOCTL_ADD failed.");
        return false;
    }
    displayIndex_ = static_cast<int>(res);
    startHeartbeat();
    // Immediate ping right after add.
    ioctl(kVddIoctlUpdate, nullptr, 0);

    IL_LOG_INFO(kTag, "Added Parsec virtual display index=" + std::to_string(displayIndex_));

    // Wait up to 3 seconds for Windows Display Manager to attach the indirect monitor.
    std::wstring devName;
    for (int attempt = 0; attempt < 30; ++attempt) {
        devName = findVddDeviceName();
        if (!devName.empty()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    if (devName.empty()) {
        IL_LOG_WARN(kTag, "Parsec virtual display did not enumerate in time.");
        return false;
    }

    info_.active = true;
    info_.displayIndex = displayIndex_;
    info_.deviceName = devName;

    configureDisplayMode(width, height, refreshHz, orientation);
    return true;
}

bool ParsecVdd::configureDisplayMode(uint32_t width, uint32_t height, uint32_t refreshHz,
                                     OrientationLock orientation) {
    if (info_.deviceName.empty()) {
        info_.deviceName = findVddDeviceName();
        if (info_.deviceName.empty()) {
            return false;
        }
    }

    const bool wantPortrait = (orientation == OrientationLock::Portrait);
    const uint32_t baseW = std::max(width, height);
    const uint32_t baseH = std::min(width, height);
    const uint32_t targetW = wantPortrait ? baseH : baseW;
    const uint32_t targetH = wantPortrait ? baseW : baseH;

    // Pick exact or closest supported mode from EnumDisplaySettingsW.
    DEVMODEW bestMode{};
    bestMode.dmSize = sizeof(bestMode);
    bool foundExact = false;
    bool foundAny = false;
    int64_t bestScore = INT64_MAX;

    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD modeIdx = 0; EnumDisplaySettingsW(info_.deviceName.c_str(), modeIdx, &dm); ++modeIdx) {
        if (dm.dmBitsPerPel != 32) {
            continue;
        }
        const int64_t dw = std::abs(static_cast<int64_t>(dm.dmPelsWidth) - static_cast<int64_t>(targetW));
        const int64_t dh = std::abs(static_cast<int64_t>(dm.dmPelsHeight) - static_cast<int64_t>(targetH));
        const int64_t dz = std::abs(static_cast<int64_t>(dm.dmDisplayFrequency) - static_cast<int64_t>(refreshHz));
        const int64_t score = (dw + dh) * 1000 + dz;
        if (dw == 0 && dh == 0 && dz == 0) {
            bestMode = dm;
            foundExact = true;
            foundAny = true;
            break;
        }
        if (score < bestScore) {
            bestScore = score;
            bestMode = dm;
            foundAny = true;
        }
    }

    if (foundAny) {
        bestMode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
        if (!foundExact && wantPortrait && bestMode.dmPelsWidth > bestMode.dmPelsHeight) {
            // Rotate landscape fallback mode 90 degrees into portrait.
            std::swap(bestMode.dmPelsWidth, bestMode.dmPelsHeight);
            bestMode.dmDisplayOrientation = DMDO_90;
            bestMode.dmFields |= DM_DISPLAYORIENTATION;
        } else if (!wantPortrait && bestMode.dmPelsWidth > bestMode.dmPelsHeight) {
            bestMode.dmDisplayOrientation = DMDO_DEFAULT;
            bestMode.dmFields |= DM_DISPLAYORIENTATION;
        }

        LONG res = ChangeDisplaySettingsExW(info_.deviceName.c_str(), &bestMode, nullptr,
                                            CDS_UPDATEREGISTRY | CDS_GLOBAL, nullptr);
        if (res != DISP_CHANGE_SUCCESSFUL) {
            res = ChangeDisplaySettingsExW(info_.deviceName.c_str(), &bestMode, nullptr, 0, nullptr);
        }
        if (res != DISP_CHANGE_SUCCESSFUL) {
            IL_LOG_WARN(kTag, "ChangeDisplaySettingsExW failed with code " + std::to_string(res));
        }
    }

    RECT r{};
    uint32_t w = 0, h = 0, hz = 60;
    if (queryDisplayRect(info_.deviceName, r, w, h, hz)) {
        info_.rect = r;
        info_.width = w;
        info_.height = h;
        info_.refreshHz = hz;
        info_.portrait = (h > w);
        IL_LOG_INFO(kTag, "Virtual display active: " + std::to_string(w) + "x" + std::to_string(h) +
                              "@" + std::to_string(hz) + "Hz at (" + std::to_string(r.left) + "," +
                              std::to_string(r.top) + ")");
        return true;
    }
    return false;
}

void ParsecVdd::removeDisplay() {
    if (displayIndex_ < 0 || handle_ == INVALID_HANDLE_VALUE) {
        return;
    }
    const int idx = displayIndex_;
    displayIndex_ = -1;
    info_ = VirtualDisplayInfo{};

    // Per Parsec VDD spec: 16-bit big-endian index payload.
    const UINT16 beIdx = static_cast<UINT16>(((idx & 0xFF) << 8) | ((idx >> 8) & 0xFF));
    ioctl(kVddIoctlRemove, &beIdx, sizeof(beIdx));
    ioctl(kVddIoctlUpdate, nullptr, 0);
    stopHeartbeat();
    IL_LOG_INFO(kTag, "Removed Parsec virtual display index=" + std::to_string(idx));
}

VirtualDisplayInfo ParsecVdd::info() const {
    return info_;
}

}  // namespace ipadlink::win
