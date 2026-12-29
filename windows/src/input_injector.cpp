#include "input_injector.hpp"
#include "logger.hpp"

#include <algorithm>
#include <cmath>

namespace ipadlink::win {

namespace {
constexpr const char* kTag = "input";
}

InputInjector::~InputInjector() {
    shutdown();
}

bool InputInjector::init() {
    if (penDevice_) {
        return true;
    }
    penDevice_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_INDIRECT);
    if (!penDevice_) {
        IL_LOG_WARN(kTag, "CreateSyntheticPointerDevice(PT_PEN) failed (err=" +
                              std::to_string(GetLastError()) + "); Mouse fallback remains active.");
        return false;
    }
    IL_LOG_INFO(kTag, "Windows Ink synthetic pen device ready (PT_PEN).");
    return true;
}

void InputInjector::shutdown() {
    if (penDevice_) {
        DestroySyntheticPointerDevice(penDevice_);
        penDevice_ = nullptr;
    }
    penInContact_ = false;
}

void InputInjector::injectPen(const InputPenPayload& p) {
    const int32_t virtualLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int32_t virtualTop = GetSystemMetrics(SM_YVIRTUALSCREEN);

    const auto pt = InputMath::mapNormalizedToVirtualScreen(
        p.normX, p.normY,
        monitorRect_.left, monitorRect_.top,
        monitorRect_.right, monitorRect_.bottom,
        virtualLeft, virtualTop);

    lastScreenX_ = pt.x + virtualLeft;
    lastScreenY_ = pt.y + virtualTop;

    if (inputMode_ == InputMode::WindowsInk && penDevice_) {
        injectPenAsWindowsInk(p, pt.x, pt.y);
    } else {
        injectPenAsMouse(p, lastScreenX_, lastScreenY_);
    }
}

void InputInjector::injectPenAsWindowsInk(const InputPenPayload& p, int32_t vx, int32_t vy) {
    POINTER_TYPE_INFO info{};
    info.type = PT_PEN;
    info.penInfo.pointerInfo.pointerType = PT_PEN;
    info.penInfo.pointerInfo.pointerId = 0;
    info.penInfo.pointerInfo.ptPixelLocation.x = vx;
    info.penInfo.pointerInfo.ptPixelLocation.y = vy;

    // POINTER_FLAG_PRIMARY is mandatory so Chromium/Electron/modern apps accept injected pen events.
    POINTER_FLAGS flags = POINTER_FLAG_PRIMARY;
    switch (p.phase) {
        case PenPhase::Hover:
            flags |= POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE;
            penInContact_ = false;
            break;
        case PenPhase::Down:
            flags |= POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN;
            penInContact_ = true;
            break;
        case PenPhase::Move:
            flags |= POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE;
            penInContact_ = true;
            break;
        case PenPhase::Up:
            flags |= POINTER_FLAG_INRANGE | POINTER_FLAG_UP;
            penInContact_ = false;
            break;
        case PenPhase::Leave:
            flags |= POINTER_FLAG_UPDATE;  // No INRANGE
            penInContact_ = false;
            break;
        case PenPhase::Cancel:
            flags |= POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE | POINTER_FLAG_CANCELED;
            penInContact_ = false;
            break;
    }
    info.penInfo.pointerInfo.pointerFlags = flags;

    info.penInfo.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y | PEN_MASK_ROTATION;
    info.penInfo.pressure = std::min<UINT32>(p.pressure, 1024u);
    info.penInfo.tiltX = std::clamp<INT32>(p.tiltX, -90, 90);
    info.penInfo.tiltY = std::clamp<INT32>(p.tiltY, -90, 90);
    info.penInfo.rotation = static_cast<UINT32>(p.rotation % 360u);

    UINT32 penFlags = PEN_FLAG_NONE;
    const bool useEraser = eraserToggled_ || ((p.flags & PenFlagEraser) != 0);
    if (useEraser) {
        penFlags |= PEN_FLAG_ERASER | PEN_FLAG_INVERTED;
    }
    if ((p.flags & PenFlagBarrelButton) != 0) {
        penFlags |= PEN_FLAG_BARREL;
    }
    info.penInfo.penFlags = penFlags;

    InjectSyntheticPointerInput(penDevice_, &info, 1);
}

void InputInjector::sendMouseAbsolute(int32_t screenX, int32_t screenY, DWORD flags, DWORD mouseData) {
    const int32_t vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int32_t vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int32_t vW = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int32_t vH = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

    const LONG absX = static_cast<LONG>(std::lround(
        (static_cast<double>(screenX - vLeft) / static_cast<double>(vW)) * 65535.0));
    const LONG absY = static_cast<LONG>(std::lround(
        (static_cast<double>(screenY - vTop) / static_cast<double>(vH)) * 65535.0));

    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = std::clamp<LONG>(absX, 0, 65535);
    in.mi.dy = std::clamp<LONG>(absY, 0, 65535);
    in.mi.mouseData = mouseData;
    in.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE | flags;
    SendInput(1, &in, sizeof(in));
}

void InputInjector::injectPenAsMouse(const InputPenPayload& p, int32_t screenX, int32_t screenY) {
    switch (p.phase) {
        case PenPhase::Hover:
        case PenPhase::Move:
            sendMouseAbsolute(screenX, screenY, 0);
            break;
        case PenPhase::Down:
            sendMouseAbsolute(screenX, screenY, MOUSEEVENTF_LEFTDOWN);
            penInContact_ = true;
            break;
        case PenPhase::Up:
        case PenPhase::Cancel:
            sendMouseAbsolute(screenX, screenY, MOUSEEVENTF_LEFTUP);
            penInContact_ = false;
            break;
        case PenPhase::Leave:
            if (penInContact_) {
                sendMouseAbsolute(screenX, screenY, MOUSEEVENTF_LEFTUP);
                penInContact_ = false;
            }
            break;
    }
}

void InputInjector::injectTouch(const InputTouchPayload& p) {
    const int32_t virtualLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int32_t virtualTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const auto pt = InputMath::mapNormalizedToVirtualScreen(
        p.normX, p.normY,
        monitorRect_.left, monitorRect_.top,
        monitorRect_.right, monitorRect_.bottom,
        virtualLeft, virtualTop);
    const int32_t sx = pt.x + virtualLeft;
    const int32_t sy = pt.y + virtualTop;
    lastScreenX_ = sx;
    lastScreenY_ = sy;

    switch (p.gesture) {
        case TouchGesture::TapDown:
            sendMouseAbsolute(sx, sy, MOUSEEVENTF_LEFTDOWN);
            break;
        case TouchGesture::TapMove:
            sendMouseAbsolute(sx, sy, 0);
            break;
        case TouchGesture::TapUp:
            sendMouseAbsolute(sx, sy, MOUSEEVENTF_LEFTUP);
            break;
        case TouchGesture::RightClick:
            sendMouseAbsolute(sx, sy, MOUSEEVENTF_RIGHTDOWN);
            sendMouseAbsolute(sx, sy, MOUSEEVENTF_RIGHTUP);
            break;
        case TouchGesture::Scroll: {
            const int32_t dy = static_cast<int32_t>(std::lround(p.deltaY * 120.0f));
            const int32_t dx = static_cast<int32_t>(std::lround(p.deltaX * 120.0f));
            if (dy != 0) {
                sendMouseAbsolute(sx, sy, MOUSEEVENTF_WHEEL, static_cast<DWORD>(dy));
            }
            if (dx != 0) {
                sendMouseAbsolute(sx, sy, MOUSEEVENTF_HWHEEL, static_cast<DWORD>(dx));
            }
            break;
        }
        case TouchGesture::PinchZoom: {
            const int32_t dy = static_cast<int32_t>(std::lround(p.deltaY * 120.0f));
            if (dy != 0) {
                INPUT ctrlDown{};
                ctrlDown.type = INPUT_KEYBOARD;
                ctrlDown.ki.wVk = VK_CONTROL;
                INPUT ctrlUp = ctrlDown;
                ctrlUp.ki.dwFlags = KEYEVENTF_KEYUP;
                SendInput(1, &ctrlDown, sizeof(ctrlDown));
                sendMouseAbsolute(sx, sy, MOUSEEVENTF_WHEEL, static_cast<DWORD>(dy));
                SendInput(1, &ctrlUp, sizeof(ctrlUp));
            }
            break;
        }
    }
}

void InputInjector::sendRightClickAtLast() {
    sendMouseAbsolute(lastScreenX_, lastScreenY_, MOUSEEVENTF_RIGHTDOWN);
    sendMouseAbsolute(lastScreenX_, lastScreenY_, MOUSEEVENTF_RIGHTUP);
}

void InputInjector::sendUndoCtrlZ() {
    INPUT inputs[4]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_CONTROL;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 'Z';
    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = 'Z';
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[3].type = INPUT_KEYBOARD;
    inputs[3].ki.wVk = VK_CONTROL;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, inputs, sizeof(INPUT));
}

void InputInjector::injectPencilAction(const InputPencilActionPayload& p) {
    if (p.action == PencilActionType::DoubleTap) {
        eraserToggled_ = !eraserToggled_;
        IL_LOG_INFO(kTag, std::string("Double-Tap: Eraser mode ") + (eraserToggled_ ? "ON" : "OFF"));
    } else if (p.action == PencilActionType::Squeeze) {
        switch (squeezeAction_) {
            case SqueezeAction::RightClick:
                sendRightClickAtLast();
                break;
            case SqueezeAction::UndoCtrlZ:
                sendUndoCtrlZ();
                break;
            case SqueezeAction::ToggleEraser:
                eraserToggled_ = !eraserToggled_;
                break;
        }
    }
}

}  // namespace ipadlink::win
