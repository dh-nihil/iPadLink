#pragma once

#include "ipadlink/protocol.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace ipadlink::win {

enum class VddDeviceStatus {
    Ok = 0,
    Inaccessible,
    Unknown,
    UnknownProblem,
    Disabled,
    DriverError,
    RestartRequired,
    DisabledService,
    NotInstalled,
};

struct VirtualDisplayInfo {
    bool active = false;
    int displayIndex = -1;
    std::wstring deviceName;  // e.g. \\.\DISPLAY2
    RECT rect{};
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t refreshHz = 60;
    bool portrait = false;
};

class ParsecVdd {
public:
    ParsecVdd() = default;
    ~ParsecVdd();

    ParsecVdd(const ParsecVdd&) = delete;
    ParsecVdd& operator=(const ParsecVdd&) = delete;

    static VddDeviceStatus queryStatus();
    static std::string statusToString(VddDeviceStatus status);

    bool open();
    void close();
    [[nodiscard]] bool isOpen() const noexcept { return handle_ != INVALID_HANDLE_VALUE; }
    [[nodiscard]] int driverMinorVersion() const;

    // Pins virtual display rendering to the preferred GPU (e.g., AMD RX 9060 XT, VendorId 0x1002).
    bool setRenderAdapter(LUID luid);
    bool pinToAmdOrPrimaryAdapter();

    // Adds a virtual display, starts the 80ms heartbeat watchdog thread, and waits for Windows enum.
    bool addDisplay(uint32_t width, uint32_t height, uint32_t refreshHz, OrientationLock orientation);
    bool configureDisplayMode(uint32_t width, uint32_t height, uint32_t refreshHz, OrientationLock orientation);
    void removeDisplay();

    [[nodiscard]] VirtualDisplayInfo info() const;
    [[nodiscard]] bool hasActiveDisplay() const noexcept { return displayIndex_ >= 0; }

private:
    DWORD ioctl(DWORD code, const void* inData, size_t inSize) const;
    void startHeartbeat();
    void stopHeartbeat();
    std::wstring findVddDeviceName() const;
    bool queryDisplayRect(const std::wstring& deviceName, RECT& outRect,
                          uint32_t& outW, uint32_t& outH, uint32_t& outHz) const;

    HANDLE handle_ = INVALID_HANDLE_VALUE;
    int displayIndex_ = -1;
    VirtualDisplayInfo info_;

    std::atomic<bool> heartbeatRunning_{false};
    std::thread heartbeatThread_;
};

}  // namespace ipadlink::win
