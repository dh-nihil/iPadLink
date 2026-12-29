#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace ipadlink::win {

enum class BleHidState {
    Stopped,
    Unsupported,
    Advertising,
    Connected,
    Error,
};

// Native Windows 11 BLE HID-over-GATT (0x1812) Peripheral exposing Mouse + Keyboard + Consumer keys
// so iPadOS natively pairs with the PC with zero dongles and zero AssistiveTouch setup.
class BleHidPeripheral {
public:
    BleHidPeripheral() = default;
    ~BleHidPeripheral();

    BleHidPeripheral(const BleHidPeripheral&) = delete;
    BleHidPeripheral& operator=(const BleHidPeripheral&) = delete;

    void start();
    void stop();

    [[nodiscard]] BleHidState state() const noexcept { return state_.load(); }
    [[nodiscard]] bool isConnected() const noexcept { return state_.load() == BleHidState::Connected; }
    [[nodiscard]] std::string statusText() const;

    // Report ID 1: Relative mouse (buttons bitmask: 0x01=Left, 0x02=Right, 0x04=Middle).
    void sendMouseReport(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel = 0, int8_t pan = 0);

    // Report ID 2: Standard boot-compatible keyboard report with optional Ctrl -> Cmd mapping.
    void sendKeyboardKey(uint32_t winVk, bool isDown, bool mapCtrlToCmd = true);
    void releaseAllKeys();

    // Report ID 3: Consumer Control (e.g. Home = 0x0223, Vol+ = 0x00E9, Vol- = 0x00EA, Mute = 0x00E2).
    void sendConsumerKey(uint16_t usage16);

private:
    void workerMain();
    void pushKeyboardReportLocked();

    std::atomic<bool> running_{false};
    std::atomic<BleHidState> state_{BleHidState::Stopped};
    std::thread thread_;
};

}  // namespace ipadlink::win
