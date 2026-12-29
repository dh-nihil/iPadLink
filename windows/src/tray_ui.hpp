#pragma once

#include "session_manager.hpp"

#include <windows.h>

namespace ipadlink::win {

class TrayUI {
public:
    TrayUI(HINSTANCE hInstance, SessionManager& session);
    ~TrayUI();

    TrayUI(const TrayUI&) = delete;
    TrayUI& operator=(const TrayUI&) = delete;

    bool create();
    void destroy();
    void showMiniPanel();
    void updateUi(const SessionStatus& st);

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void createControls(HWND hwnd);
    void syncControlsFromConfig();
    void applyControlsToConfig();
    void showTrayMenu();

    HINSTANCE hInstance_;
    SessionManager& session_;
    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    bool trayAdded_ = false;

    HWND lblStatus_ = nullptr;
    HWND lblStats_ = nullptr;
    HWND lblVdd_ = nullptr;
    HWND lblBle_ = nullptr;
    HWND btnMod1_ = nullptr;
    HWND btnMod2_ = nullptr;
    HWND cmbPreset_ = nullptr;
    HWND cmbCodec_ = nullptr;
    HWND cmbInput_ = nullptr;
    HWND cmbSqueeze_ = nullptr;
    HWND cmbOrient_ = nullptr;
    HWND chkCtrlCmd_ = nullptr;
    HWND btnIdle_ = nullptr;
};

}  // namespace ipadlink::win
