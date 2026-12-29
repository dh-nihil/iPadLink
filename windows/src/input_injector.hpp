#pragma once

#include "ipadlink/protocol.hpp"

#include <windows.h>

namespace ipadlink::win {

class InputInjector {
public:
    InputInjector() = default;
    ~InputInjector();

    InputInjector(const InputInjector&) = delete;
    InputInjector& operator=(const InputInjector&) = delete;

    bool init();
    void shutdown();

    void setTargetMonitorRect(const RECT& rect) noexcept { monitorRect_ = rect; }
    void setInputMode(InputMode mode) noexcept { inputMode_ = mode; }
    void setSqueezeAction(SqueezeAction action) noexcept { squeezeAction_ = action; }
    [[nodiscard]] bool isEraserToggled() const noexcept { return eraserToggled_; }

    void injectPen(const InputPenPayload& p);
    void injectTouch(const InputTouchPayload& p);
    void injectPencilAction(const InputPencilActionPayload& p);

private:
    void injectPenAsWindowsInk(const InputPenPayload& p, int32_t vx, int32_t vy);
    void injectPenAsMouse(const InputPenPayload& p, int32_t screenX, int32_t screenY);
    void sendMouseAbsolute(int32_t screenX, int32_t screenY, DWORD flags, DWORD mouseData = 0);
    void sendRightClickAtLast();
    void sendUndoCtrlZ();

    HSYNTHETICPOINTERDEVICE penDevice_ = nullptr;
    RECT monitorRect_{0, 0, 1920, 1080};
    InputMode inputMode_ = InputMode::WindowsInk;
    SqueezeAction squeezeAction_ = SqueezeAction::RightClick;
    bool eraserToggled_ = false;
    bool penInContact_ = false;
    int32_t lastScreenX_ = 0;
    int32_t lastScreenY_ = 0;
};

}  // namespace ipadlink::win
