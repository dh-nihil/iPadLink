#pragma once

#include "ipadlink/protocol.hpp"

#include <cstdint>
#include <string>

namespace ipadlink::win {

struct AppConfig {
    QualityPreset qualityPreset = QualityPreset::Retina;
    VideoCodec codec = VideoCodec::Hevc;
    InputMode inputMode = InputMode::WindowsInk;
    SqueezeAction squeezeAction = SqueezeAction::RightClick;
    OrientationLock orientationLock = OrientationLock::Landscape;
    bool pencilOnlyLock = false;
    bool showHud = true;
    bool alwaysOnTop = false;
    bool muted = false;
    float volume = 1.0f;  // 0.0 .. 1.0
    bool mapCtrlToCmd = true;

    [[nodiscard]] uint32_t targetBitrateKbps() const noexcept;
    [[nodiscard]] uint32_t maxWidthForPreset(uint32_t nativeWidth) const noexcept;
    [[nodiscard]] uint32_t maxHeightForPreset(uint32_t nativeHeight) const noexcept;
    [[nodiscard]] SettingsSyncPayload toSyncPayload() const noexcept;
};

AppConfig loadConfig();
void saveConfig(const AppConfig& cfg);
std::wstring getConfigPath();

}  // namespace ipadlink::win
