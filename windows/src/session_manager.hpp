#pragma once

#include "usbmux_client.hpp"
#include "ble_hid_peripheral.hpp"
#include "config.hpp"
#include "dxgi_capture.hpp"
#include "input_injector.hpp"
#include "parsec_vdd.hpp"
#include "viewer_window.hpp"
#include "wasapi_audio.hpp"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace ipadlink::win {

enum class ActiveMode {
    Idle,
    WinToIpad,  // Mod 1: Secondary monitor + Apple Pencil Windows Ink
    IpadToWin,  // Mod 2: ReplayKit screen + audio + BLE HID control
};

struct SessionStatus {
    ActiveMode mode = ActiveMode::Idle;
    bool usbmuxReachable = false;
    bool ipadAttached = false;
    bool connected = false;
    bool vddInstalled = false;
    bool vddActive = false;
    std::string statusText;
    std::string encoderOrDecoderName;
    std::string bleStatus;
    uint32_t width = 0;
    uint32_t height = 0;
    double fps = 0.0;
    double rttMs = 0.0;
    double mbps = 0.0;
    bool eraserActive = false;
};

class SessionManager {
public:
    using StatusCallback = std::function<void(const SessionStatus&)>;

    explicit SessionManager(HINSTANCE hInstance);
    ~SessionManager();

    SessionManager(const SessionManager&) = delete;
    SessionManager& operator=(const SessionManager&) = delete;

    void start(StatusCallback onStatus);
    void stop();

    // Instant mutually-exclusive mode switching (no cable replug required).
    void switchToMode(ActiveMode mode);
    void applyConfig(const AppConfig& newConfig);
    [[nodiscard]] AppConfig config() const;
    [[nodiscard]] SessionStatus status() const;
    [[nodiscard]] ViewerWindow& viewer() noexcept { return viewer_; }

private:
    void stopActiveWorker();
    void runWinToIpadLoop();
    void runIpadToWinLoop();
    void publishStatus();
    void sendSettingsToIpad(SOCKET sock);

    HINSTANCE hInstance_;
    AppConfig config_;
    mutable std::mutex cfgMutex_;

    UsbmuxClient usbmux_;
    ParsecVdd vdd_;
    InputInjector input_;
    WasapiAudio audio_;
    BleHidPeripheral ble_;
    ViewerWindow viewer_;

    std::atomic<ActiveMode> desiredMode_{ActiveMode::WinToIpad};
    std::atomic<bool> appRunning_{false};
    std::atomic<bool> workerStop_{false};
    std::atomic<bool> forceIdr_{false};
    std::atomic<bool> settingsDirty_{false};
    std::atomic<bool> vddReconfigDirty_{false};
    std::atomic<uint32_t> seq_{1};

    std::thread workerThread_;
    mutable std::mutex statusMutex_;
    SessionStatus status_;
    StatusCallback statusCallback_;
};

}  // namespace ipadlink::win
