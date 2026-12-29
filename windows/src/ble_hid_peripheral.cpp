#include "ble_hid_peripheral.hpp"
#include "logger.hpp"

#include <windows.h>

#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <mutex>

namespace ipadlink::win {

namespace {

constexpr const char* kTag = "ble-hid";

using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace winrt::Windows::Storage::Streams;

// Standard composite HID Report Map:
//   Report ID 1: Mouse (buttons, rel X, rel Y, wheel, horizontal pan)
//   Report ID 2: Keyboard (modifier byte, reserved, 6 key codes)
//   Report ID 3: Consumer Control (16-bit AC/media usage: Home 0x0223, Vol+/Vol-, Mute, Play/Pause, Power/Lock)
constexpr uint8_t kHidReportMap[] = {
    // Mouse (Report ID 1)
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x02,        // Usage (Mouse)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x01,        //   Report ID (1)
    0x09, 0x01,        //   Usage (Pointer)
    0xA1, 0x00,        //   Collection (Physical)
    0x05, 0x09,        //     Usage Page (Button)
    0x19, 0x01,        //     Usage Minimum (1)
    0x29, 0x03,        //     Usage Maximum (3)
    0x15, 0x00,        //     Logical Minimum (0)
    0x25, 0x01,        //     Logical Maximum (1)
    0x95, 0x03,        //     Report Count (3)
    0x75, 0x01,        //     Report Size (1)
    0x81, 0x02,        //     Input (Data, Variable, Absolute)
    0x95, 0x01,        //     Report Count (1)
    0x75, 0x05,        //     Report Size (5)
    0x81, 0x01,        //     Input (Constant)
    0x05, 0x01,        //     Usage Page (Generic Desktop)
    0x09, 0x30,        //     Usage (X)
    0x09, 0x31,        //     Usage (Y)
    0x09, 0x38,        //     Usage (Wheel)
    0x15, 0x81,        //     Logical Minimum (-127)
    0x25, 0x7F,        //     Logical Maximum (127)
    0x75, 0x08,        //     Report Size (8)
    0x95, 0x03,        //     Report Count (3)
    0x81, 0x06,        //     Input (Data, Variable, Relative)
    0x05, 0x0C,        //     Usage Page (Consumer)
    0x0A, 0x38, 0x02,  //     Usage (AC Pan)
    0x15, 0x81,        //     Logical Minimum (-127)
    0x25, 0x7F,        //     Logical Maximum (127)
    0x75, 0x08,        //     Report Size (8)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x06,        //     Input (Data, Variable, Relative)
    0xC0,              //   End Collection
    0xC0,              // End Collection

    // Keyboard (Report ID 2)
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x06,        // Usage (Keyboard)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x02,        //   Report ID (2)
    0x05, 0x07,        //   Usage Page (Key Codes)
    0x19, 0xE0,        //   Usage Minimum (224)
    0x29, 0xE7,        //   Usage Maximum (231)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x08,        //   Report Count (8)
    0x81, 0x02,        //   Input (Data, Variable, Absolute)
    0x95, 0x01,        //   Report Count (1)
    0x75, 0x08,        //   Report Size (8)
    0x81, 0x01,        //   Input (Constant)
    0x95, 0x06,        //   Report Count (6)
    0x75, 0x08,        //   Report Size (8)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x65,        //   Logical Maximum (101)
    0x05, 0x07,        //   Usage Page (Key Codes)
    0x19, 0x00,        //   Usage Minimum (0)
    0x29, 0x65,        //   Usage Maximum (101)
    0x81, 0x00,        //   Input (Data, Array)
    0xC0,              // End Collection

    // Consumer Control (Report ID 3)
    0x05, 0x0C,        // Usage Page (Consumer Devices)
    0x09, 0x01,        // Usage (Consumer Control)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x03,        //   Report ID (3)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xFF, 0x03,  //   Logical Maximum (1023)
    0x19, 0x00,        //   Usage Minimum (0)
    0x2A, 0xFF, 0x03,  //   Usage Maximum (1023)
    0x75, 0x10,        //   Report Size (16)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x00,        //   Input (Data, Array)
    0xC0,              // End Collection
};

IBuffer makeBuffer(const uint8_t* data, size_t len) {
    DataWriter writer;
    writer.WriteBytes(winrt::array_view<const uint8_t>(data, static_cast<uint32_t>(len)));
    return writer.DetachBuffer();
}

uint8_t mapVkToHidUsage(uint32_t vk) {
    if (vk >= 'A' && vk <= 'Z') {
        return static_cast<uint8_t>(0x04 + (vk - 'A'));
    }
    if (vk >= '1' && vk <= '9') {
        return static_cast<uint8_t>(0x1E + (vk - '1'));
    }
    if (vk == '0') return 0x27;
    switch (vk) {
        case VK_RETURN:    return 0x28;
        case VK_ESCAPE:    return 0x29;
        case VK_BACK:      return 0x2A;
        case VK_TAB:       return 0x2B;
        case VK_SPACE:     return 0x2C;
        case VK_OEM_MINUS: return 0x2D;
        case VK_OEM_PLUS:  return 0x2E;
        case VK_OEM_4:     return 0x2F;
        case VK_OEM_6:     return 0x30;
        case VK_OEM_5:     return 0x31;
        case VK_OEM_1:     return 0x33;
        case VK_OEM_7:     return 0x34;
        case VK_OEM_3:     return 0x35;
        case VK_OEM_COMMA: return 0x36;
        case VK_OEM_PERIOD:return 0x37;
        case VK_OEM_2:     return 0x38;
        case VK_CAPITAL:   return 0x39;
        case VK_DELETE:    return 0x4C;
        case VK_RIGHT:     return 0x4F;
        case VK_LEFT:      return 0x50;
        case VK_DOWN:      return 0x51;
        case VK_UP:        return 0x52;
        case VK_HOME:      return 0x4A;
        case VK_END:       return 0x4D;
        case VK_PRIOR:     return 0x4B;
        case VK_NEXT:      return 0x4E;
        default: break;
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        return static_cast<uint8_t>(0x3A + (vk - VK_F1));
    }
    return 0;
}

std::mutex gBleMutex;
std::string gBleStatus = "Stopped";
GattLocalCharacteristic gMouseChar{nullptr};
GattLocalCharacteristic gKeyboardChar{nullptr};
GattLocalCharacteristic gConsumerChar{nullptr};
uint8_t gModifiers = 0;
std::array<uint8_t, 6> gPressedKeys{};

void setStatus(const std::string& text) {
    std::lock_guard<std::mutex> lock(gBleMutex);
    gBleStatus = text;
}

void notifyCharacteristic(GattLocalCharacteristic const& ch, const uint8_t* bytes, size_t len) {
    if (!ch) {
        return;
    }
    try {
        if (ch.SubscribedClients().Size() == 0) {
            return;
        }
        auto buf = makeBuffer(bytes, len);
        (void)ch.NotifyValueAsync(buf);
    } catch (...) {
        // Non-fatal: iPad may have disconnected transiently.
    }
}

}  // namespace

BleHidPeripheral::~BleHidPeripheral() {
    stop();
}

void BleHidPeripheral::start() {
    if (running_.exchange(true)) {
        return;
    }
    thread_ = std::thread([this]() { workerMain(); });
}

void BleHidPeripheral::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    state_.store(BleHidState::Stopped);
    setStatus("Stopped");
}

std::string BleHidPeripheral::statusText() const {
    std::lock_guard<std::mutex> lock(gBleMutex);
    return gBleStatus;
}

void BleHidPeripheral::workerMain() {
    // Dedicated MTA thread completely isolated from Win32 STA UI thread.
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    GattServiceProvider provider{nullptr};
    try {
        auto adapter = BluetoothAdapter::GetDefaultAsync().get();
        if (!adapter) {
            state_.store(BleHidState::Unsupported);
            setStatus("No Bluetooth adapter");
            IL_LOG_WARN(kTag, "No Bluetooth adapter found; iPad remote control disabled.");
            return;
        }
        if (!adapter.IsPeripheralRoleSupported()) {
            state_.store(BleHidState::Unsupported);
            setStatus("BLE peripheral unsupported");
            IL_LOG_WARN(kTag, "Bluetooth adapter does not support BLE Peripheral role.");
            return;
        }

        auto createResult = GattServiceProvider::CreateAsync(BluetoothUuidHelper::FromShortId(0x1812)).get();
        if (createResult.Error() != BluetoothError::Success) {
            state_.store(BleHidState::Error);
            setStatus("HID service blocked (err " + std::to_string(static_cast<int>(createResult.Error())) + ")");
            IL_LOG_WARN(kTag, "GattServiceProvider::CreateAsync(0x1812) failed: " +
                                  std::to_string(static_cast<int>(createResult.Error())));
            return;
        }
        provider = createResult.ServiceProvider();
        auto service = provider.Service();

        // 0x2A4A HID Information: version 1.11, country 0, flags=RemoteWake|NormallyConnectable (0x03)
        const uint8_t hidInfoBytes[] = {0x11, 0x01, 0x00, 0x03};
        GattLocalCharacteristicParameters hidInfoParams;
        hidInfoParams.CharacteristicProperties(GattCharacteristicProperties::Read);
        hidInfoParams.ReadProtectionLevel(GattProtectionLevel::EncryptionRequired);
        hidInfoParams.StaticValue(makeBuffer(hidInfoBytes, sizeof(hidInfoBytes)));
        (void)service.CreateCharacteristicAsync(BluetoothUuidHelper::FromShortId(0x2A4A), hidInfoParams).get();

        // 0x2A4B HID Report Map
        GattLocalCharacteristicParameters mapParams;
        mapParams.CharacteristicProperties(GattCharacteristicProperties::Read);
        mapParams.ReadProtectionLevel(GattProtectionLevel::EncryptionRequired);
        mapParams.StaticValue(makeBuffer(kHidReportMap, sizeof(kHidReportMap)));
        (void)service.CreateCharacteristicAsync(BluetoothUuidHelper::FromShortId(0x2A4B), mapParams).get();

        // 0x2A4C HID Control Point
        GattLocalCharacteristicParameters ctrlParams;
        ctrlParams.CharacteristicProperties(GattCharacteristicProperties::WriteWithoutResponse);
        ctrlParams.WriteProtectionLevel(GattProtectionLevel::EncryptionRequired);
        (void)service.CreateCharacteristicAsync(BluetoothUuidHelper::FromShortId(0x2A4C), ctrlParams).get();

        // 0x2A4E Protocol Mode (1 = Report Protocol)
        const uint8_t protoMode[] = {0x01};
        GattLocalCharacteristicParameters protoParams;
        protoParams.CharacteristicProperties(
            GattCharacteristicProperties::Read | GattCharacteristicProperties::WriteWithoutResponse);
        protoParams.ReadProtectionLevel(GattProtectionLevel::EncryptionRequired);
        protoParams.StaticValue(makeBuffer(protoMode, sizeof(protoMode)));
        (void)service.CreateCharacteristicAsync(BluetoothUuidHelper::FromShortId(0x2A4E), protoParams).get();

        auto createInputReport = [&](uint8_t reportId) -> GattLocalCharacteristic {
            GattLocalCharacteristicParameters rp;
            rp.CharacteristicProperties(
                GattCharacteristicProperties::Read | GattCharacteristicProperties::Notify);
            rp.ReadProtectionLevel(GattProtectionLevel::EncryptionRequired);
            auto res = service.CreateCharacteristicAsync(BluetoothUuidHelper::FromShortId(0x2A4D), rp).get();
            if (res.Error() != BluetoothError::Success) {
                return nullptr;
            }
            auto ch = res.Characteristic();
            // 0x2908 Report Reference Descriptor: {reportId, Input=0x01}
            const uint8_t refBytes[] = {reportId, 0x01};
            GattLocalDescriptorParameters dp;
            dp.ReadProtectionLevel(GattProtectionLevel::EncryptionRequired);
            dp.StaticValue(makeBuffer(refBytes, sizeof(refBytes)));
            (void)ch.CreateDescriptorAsync(BluetoothUuidHelper::FromShortId(0x2908), dp).get();
            return ch;
        };

        auto mouseCh = createInputReport(1);
        auto kbdCh = createInputReport(2);
        auto consCh = createInputReport(3);

        {
            std::lock_guard<std::mutex> lock(gBleMutex);
            gMouseChar = mouseCh;
            gKeyboardChar = kbdCh;
            gConsumerChar = consCh;
        }

        auto updateConnState = [this, mouseCh, kbdCh, consCh]() {
            size_t total = 0;
            if (mouseCh) total += mouseCh.SubscribedClients().Size();
            if (kbdCh) total += kbdCh.SubscribedClients().Size();
            if (consCh) total += consCh.SubscribedClients().Size();
            if (total > 0) {
                state_.store(BleHidState::Connected);
                setStatus("BLE HID Connected (iPad)");
            } else {
                state_.store(BleHidState::Advertising);
                setStatus("BLE Advertising (pair in iPad Settings)");
            }
        };

        if (mouseCh) {
            mouseCh.SubscribedClientsChanged([updateConnState](auto&&, auto&&) { updateConnState(); });
        }
        if (kbdCh) {
            kbdCh.SubscribedClientsChanged([updateConnState](auto&&, auto&&) { updateConnState(); });
        }
        if (consCh) {
            consCh.SubscribedClientsChanged([updateConnState](auto&&, auto&&) { updateConnState(); });
        }

        GattServiceProviderAdvertisingParameters adv;
        adv.IsDiscoverable(true);
        adv.IsConnectable(true);
        provider.StartAdvertising(adv);

        state_.store(BleHidState::Advertising);
        setStatus("BLE Advertising (pair in iPad Settings)");
        IL_LOG_INFO(kTag, "BLE HID service (0x1812) advertising started.");

        while (running_.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        provider.StopAdvertising();
    } catch (const winrt::hresult_error& e) {
        state_.store(BleHidState::Error);
        std::string msg = winrt::to_string(e.message());
        setStatus("BLE Error: " + msg);
        IL_LOG_ERROR(kTag, "BLE HID WinRT error: " + msg);
    } catch (...) {
        state_.store(BleHidState::Error);
        setStatus("BLE Error");
        IL_LOG_ERROR(kTag, "Unknown exception in BLE HID worker.");
    }

    {
        std::lock_guard<std::mutex> lock(gBleMutex);
        gMouseChar = nullptr;
        gKeyboardChar = nullptr;
        gConsumerChar = nullptr;
        gModifiers = 0;
        gPressedKeys.fill(0);
    }
    winrt::uninit_apartment();
}

void BleHidPeripheral::sendMouseReport(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel, int8_t pan) {
    GattLocalCharacteristic ch{nullptr};
    {
        std::lock_guard<std::mutex> lock(gBleMutex);
        ch = gMouseChar;
    }
    const uint8_t report[5] = {
        static_cast<uint8_t>(buttons & 0x07u),
        static_cast<uint8_t>(dx),
        static_cast<uint8_t>(dy),
        static_cast<uint8_t>(wheel),
        static_cast<uint8_t>(pan),
    };
    notifyCharacteristic(ch, report, sizeof(report));
}

void BleHidPeripheral::pushKeyboardReportLocked() {
    uint8_t report[8]{};
    report[0] = gModifiers;
    report[1] = 0x00;
    for (size_t i = 0; i < 6; ++i) {
        report[2 + i] = gPressedKeys[i];
    }
    notifyCharacteristic(gKeyboardChar, report, sizeof(report));
}

void BleHidPeripheral::sendKeyboardKey(uint32_t winVk, bool isDown, bool mapCtrlToCmd) {
    std::lock_guard<std::mutex> lock(gBleMutex);
    if (!gKeyboardChar) {
        return;
    }

    uint8_t modBit = 0;
    if (winVk == VK_CONTROL || winVk == VK_LCONTROL) {
        modBit = mapCtrlToCmd ? 0x08u : 0x01u;  // Left GUI (Cmd) or Left Ctrl
    } else if (winVk == VK_RCONTROL) {
        modBit = mapCtrlToCmd ? 0x80u : 0x10u;  // Right GUI (Cmd) or Right Ctrl
    } else if (winVk == VK_SHIFT || winVk == VK_LSHIFT) {
        modBit = 0x02u;
    } else if (winVk == VK_RSHIFT) {
        modBit = 0x20u;
    } else if (winVk == VK_MENU || winVk == VK_LMENU) {
        modBit = 0x04u;
    } else if (winVk == VK_RMENU) {
        modBit = 0x40u;
    } else if (winVk == VK_LWIN) {
        modBit = 0x08u;
    } else if (winVk == VK_RWIN) {
        modBit = 0x80u;
    }

    if (modBit != 0) {
        if (isDown) {
            gModifiers |= modBit;
        } else {
            gModifiers &= static_cast<uint8_t>(~modBit);
        }
        pushKeyboardReportLocked();
        return;
    }

    const uint8_t usage = mapVkToHidUsage(winVk);
    if (usage == 0) {
        return;
    }
    if (isDown) {
        bool already = false;
        for (uint8_t k : gPressedKeys) {
            if (k == usage) {
                already = true;
                break;
            }
        }
        if (!already) {
            for (uint8_t& k : gPressedKeys) {
                if (k == 0) {
                    k = usage;
                    break;
                }
            }
        }
    } else {
        for (uint8_t& k : gPressedKeys) {
            if (k == usage) {
                k = 0;
            }
        }
    }
    pushKeyboardReportLocked();
}

void BleHidPeripheral::releaseAllKeys() {
    std::lock_guard<std::mutex> lock(gBleMutex);
    gModifiers = 0;
    gPressedKeys.fill(0);
    if (gKeyboardChar) {
        pushKeyboardReportLocked();
    }
    if (gMouseChar) {
        const uint8_t zero[5]{};
        notifyCharacteristic(gMouseChar, zero, sizeof(zero));
    }
}

void BleHidPeripheral::sendConsumerKey(uint16_t usage16) {
    GattLocalCharacteristic ch{nullptr};
    {
        std::lock_guard<std::mutex> lock(gBleMutex);
        ch = gConsumerChar;
    }
    if (!ch) {
        return;
    }
    const uint8_t down[2] = {
        static_cast<uint8_t>(usage16 & 0xFFu),
        static_cast<uint8_t>((usage16 >> 8) & 0xFFu),
    };
    const uint8_t up[2] = {0, 0};
    notifyCharacteristic(ch, down, sizeof(down));
    notifyCharacteristic(ch, up, sizeof(up));
}

}  // namespace ipadlink::win
