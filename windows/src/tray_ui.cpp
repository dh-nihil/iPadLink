#include "tray_ui.hpp"

#include <shellapi.h>

#include <cstdio>
#include <string>

namespace ipadlink::win {

namespace {

constexpr const wchar_t* kTrayClass = L"iPadLinkTrayControl";
constexpr UINT kTrayMsg = WM_APP + 1;
constexpr UINT kStatusMsg = WM_APP + 2;
constexpr UINT kTrayId = 1;

constexpr int kIdBtnMod1 = 2001;
constexpr int kIdBtnMod2 = 2002;
constexpr int kIdBtnIdle = 2003;
constexpr int kIdCmbPreset = 2010;
constexpr int kIdCmbCodec = 2011;
constexpr int kIdCmbInput = 2012;
constexpr int kIdCmbSqueeze = 2013;
constexpr int kIdCmbOrient = 2014;
constexpr int kIdChkCtrlCmd = 2015;

constexpr UINT kMenuShow = 3001;
constexpr UINT kMenuMod1 = 3002;
constexpr UINT kMenuMod2 = 3003;
constexpr UINT kMenuExit = 3004;

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

}  // namespace

TrayUI::TrayUI(HINSTANCE hInstance, SessionManager& session)
    : hInstance_(hInstance), session_(session) {}

TrayUI::~TrayUI() {
    destroy();
}

bool TrayUI::create() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TrayUI::wndProc;
    wc.hInstance = hInstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kTrayClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kTrayClass,
        L"iPadLink — Kontrol Paneli",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 390, 420,
        nullptr, nullptr, hInstance_, this);
    if (!hwnd_) {
        return false;
    }

    font_ = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    createControls(hwnd_);
    syncControlsFromConfig();

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayMsg;
    nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"iPadLink — Çift Yönlü iPad USB Monitör");
    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;

    // Show control panel on first launch so user sees instant USB/VDD/BLE status.
    showMiniPanel();
    return true;
}

void TrayUI::destroy() {
    if (trayAdded_ && hwnd_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = kTrayId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        trayAdded_ = false;
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

void TrayUI::createControls(HWND hwnd) {
    auto addLabel = [&](const wchar_t* text, int x, int y, int w, int h) -> HWND {
        HWND ctl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE,
                                   x, y, w, h, hwnd, nullptr, hInstance_, nullptr);
        SendMessageW(ctl, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        return ctl;
    };
    auto addCombo = [&](int id, int x, int y, int w) -> HWND {
        HWND ctl = CreateWindowExW(0, L"COMBOBOX", L"",
                                   WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                                   x, y, w, 160, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                   hInstance_, nullptr);
        SendMessageW(ctl, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        return ctl;
    };

    lblStatus_ = addLabel(L"Durum: Başlatılıyor...", 16, 14, 345, 22);
    lblStats_  = addLabel(L"FPS: -  |  RTT: -  |  Mbps: -", 16, 38, 345, 22);
    lblVdd_    = addLabel(L"Parsec VDD: Kontrol ediliyor...", 16, 62, 345, 22);
    lblBle_    = addLabel(L"BLE HID: -", 16, 86, 345, 22);

    btnMod1_ = CreateWindowExW(0, L"BUTTON", L"Mod 1: Win → iPad",
                               WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                               16, 118, 165, 34, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnMod1)), hInstance_, nullptr);
    btnMod2_ = CreateWindowExW(0, L"BUTTON", L"Mod 2: iPad → Win",
                               WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                               190, 118, 165, 34, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnMod2)), hInstance_, nullptr);
    btnIdle_ = CreateWindowExW(0, L"BUTTON", L"Durdur / Bekle",
                               WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                               16, 158, 339, 26, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnIdle)), hInstance_, nullptr);
    SendMessageW(btnMod1_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    SendMessageW(btnMod2_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    SendMessageW(btnIdle_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);

    addLabel(L"Kalite Profili:", 16, 198, 130, 22);
    cmbPreset_ = addCombo(kIdCmbPreset, 155, 195, 200);
    SendMessageW(cmbPreset_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Retina Doğal (45 Mbps)"));
    SendMessageW(cmbPreset_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Dengeli (28 Mbps)"));
    SendMessageW(cmbPreset_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Hızlı / Min Gecikme (18 Mbps)"));

    addLabel(L"Video Codec:", 16, 232, 130, 22);
    cmbCodec_ = addCombo(kIdCmbCodec, 155, 229, 200);
    SendMessageW(cmbCodec_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"HEVC / H.265 (Önerilen)"));
    SendMessageW(cmbCodec_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"H.264 / AVC"));

    addLabel(L"Kalem Modu:", 16, 266, 130, 22);
    cmbInput_ = addCombo(kIdCmbInput, 155, 263, 200);
    SendMessageW(cmbInput_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Windows Ink (PT_PEN)"));
    SendMessageW(cmbInput_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fare Emülasyonu"));

    addLabel(L"Pencil Pro Sıkma:", 16, 300, 130, 22);
    cmbSqueeze_ = addCombo(kIdCmbSqueeze, 155, 297, 200);
    SendMessageW(cmbSqueeze_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Sağ Tık"));
    SendMessageW(cmbSqueeze_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Geri Al (Ctrl+Z)"));
    SendMessageW(cmbSqueeze_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Silgi Değiştir"));

    addLabel(L"Yön Kilidi:", 16, 334, 130, 22);
    cmbOrient_ = addCombo(kIdCmbOrient, 155, 331, 200);
    SendMessageW(cmbOrient_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Yatay Kilitli (Varsayılan)"));
    SendMessageW(cmbOrient_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Otomatik Döndür"));
    SendMessageW(cmbOrient_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Dikey Kilitli"));

    chkCtrlCmd_ = CreateWindowExW(0, L"BUTTON", L"Mod 2: Ctrl tuşunu iPad Cmd olarak gönder",
                                  WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                  16, 362, 340, 22, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdChkCtrlCmd)), hInstance_, nullptr);
    SendMessageW(chkCtrlCmd_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
}

void TrayUI::syncControlsFromConfig() {
    const auto cfg = session_.config();
    SendMessageW(cmbPreset_, CB_SETCURSEL, static_cast<WPARAM>(cfg.qualityPreset), 0);
    SendMessageW(cmbCodec_, CB_SETCURSEL, (cfg.codec == VideoCodec::Hevc) ? 0 : 1, 0);
    SendMessageW(cmbInput_, CB_SETCURSEL, static_cast<WPARAM>(cfg.inputMode), 0);
    SendMessageW(cmbSqueeze_, CB_SETCURSEL, static_cast<WPARAM>(cfg.squeezeAction), 0);
    SendMessageW(cmbOrient_, CB_SETCURSEL, static_cast<WPARAM>(cfg.orientationLock), 0);
    SendMessageW(chkCtrlCmd_, BM_SETCHECK, cfg.mapCtrlToCmd ? BST_CHECKED : BST_UNCHECKED, 0);
}

void TrayUI::applyControlsToConfig() {
    AppConfig cfg = session_.config();
    cfg.qualityPreset = static_cast<QualityPreset>(SendMessageW(cmbPreset_, CB_GETCURSEL, 0, 0));
    cfg.codec = (SendMessageW(cmbCodec_, CB_GETCURSEL, 0, 0) == 0) ? VideoCodec::Hevc : VideoCodec::H264;
    cfg.inputMode = static_cast<InputMode>(SendMessageW(cmbInput_, CB_GETCURSEL, 0, 0));
    cfg.squeezeAction = static_cast<SqueezeAction>(SendMessageW(cmbSqueeze_, CB_GETCURSEL, 0, 0));
    cfg.orientationLock = static_cast<OrientationLock>(SendMessageW(cmbOrient_, CB_GETCURSEL, 0, 0));
    cfg.mapCtrlToCmd = (SendMessageW(chkCtrlCmd_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    session_.applyConfig(cfg);
}

void TrayUI::showMiniPanel() {
    if (!hwnd_) return;
    syncControlsFromConfig();
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void TrayUI::updateUi(const SessionStatus& /*st*/) {
    if (hwnd_) {
        PostMessageW(hwnd_, kStatusMsg, 0, 0);
    }
}

void TrayUI::showTrayMenu() {
    POINT pt{};
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kMenuShow, L"Kontrol Panelini Aç");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuMod1, L"Mod 1: Win → iPad");
    AppendMenuW(menu, MF_STRING, kMenuMod2, L"Mod 2: iPad → Win");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuExit, L"Çıkış");

    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    switch (cmd) {
        case kMenuShow: showMiniPanel(); break;
        case kMenuMod1: session_.switchToMode(ActiveMode::WinToIpad); break;
        case kMenuMod2: session_.switchToMode(ActiveMode::IpadToWin); break;
        case kMenuExit: PostQuitMessage(0); break;
        default: break;
    }
}

LRESULT CALLBACK TrayUI::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    TrayUI* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<TrayUI*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<TrayUI*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handleMessage(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT TrayUI::handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case kTrayMsg:
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                showMiniPanel();
            } else if (lp == WM_RBUTTONUP) {
                showTrayMenu();
            }
            return 0;

        case kStatusMsg: {
            const auto st = session_.status();
            std::wstring statusLine = L"Durum: " + widen(st.statusText);
            if (!st.encoderOrDecoderName.empty()) {
                statusLine += L" (" + widen(st.encoderOrDecoderName) + L")";
            }
            SetWindowTextW(lblStatus_, statusLine.c_str());

            wchar_t statsBuf[160];
            swprintf_s(statsBuf, L"FPS: %.0f  |  RTT: %.1f ms  |  Mbps: %.1f  |  %ux%u",
                       st.fps, st.rttMs, st.mbps, st.width, st.height);
            SetWindowTextW(lblStats_, statsBuf);

            std::wstring vddLine = st.vddInstalled
                                       ? (st.vddActive ? L"Parsec VDD: Aktif" : L"Parsec VDD: Kurulu (Beklemede)")
                                       : L"Parsec VDD: Kurulu değil (setup-windows.ps1 çalıştırın)";
            SetWindowTextW(lblVdd_, vddLine.c_str());

            std::wstring bleLine = L"BLE HID: " + widen(st.bleStatus);
            SetWindowTextW(lblBle_, bleLine.c_str());
            return 0;
        }

        case WM_COMMAND: {
            const int id = LOWORD(wp);
            const int code = HIWORD(wp);
            if (id == kIdBtnMod1) {
                session_.switchToMode(ActiveMode::WinToIpad);
            } else if (id == kIdBtnMod2) {
                session_.switchToMode(ActiveMode::IpadToWin);
            } else if (id == kIdBtnIdle) {
                session_.switchToMode(ActiveMode::Idle);
            } else if ((id >= kIdCmbPreset && id <= kIdCmbOrient && code == CBN_SELCHANGE) ||
                       (id == kIdChkCtrlCmd && code == BN_CLICKED)) {
                applyControlsToConfig();
            }
            return 0;
        }

        case WM_CLOSE:
            // Closing mini panel keeps app running silently in system tray.
            ShowWindow(hwnd, SW_HIDE);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace ipadlink::win
