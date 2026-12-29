#include "config.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cwchar>

namespace ipadlink::win {

namespace {

int readInt(const wchar_t* key, int fallback, const std::wstring& path) {
    return static_cast<int>(GetPrivateProfileIntW(L"iPadLink", key, fallback, path.c_str()));
}

void writeInt(const wchar_t* key, int value, const std::wstring& path) {
    wchar_t buf[32];
    swprintf_s(buf, L"%d", value);
    WritePrivateProfileStringW(L"iPadLink", key, buf, path.c_str());
}

}  // namespace

uint32_t AppConfig::targetBitrateKbps() const noexcept {
    switch (qualityPreset) {
        case QualityPreset::Retina:
            return (codec == VideoCodec::Hevc) ? 45000u : 55000u;
        case QualityPreset::Balanced:
            return (codec == VideoCodec::Hevc) ? 28000u : 35000u;
        case QualityPreset::Fast:
            return (codec == VideoCodec::Hevc) ? 18000u : 22000u;
    }
    return 45000u;
}

uint32_t AppConfig::maxWidthForPreset(uint32_t nativeWidth) const noexcept {
    if (nativeWidth == 0) {
        nativeWidth = 2360;
    }
    switch (qualityPreset) {
        case QualityPreset::Retina:   return nativeWidth;
        case QualityPreset::Balanced: return std::min<uint32_t>(nativeWidth, 2048);
        case QualityPreset::Fast:     return std::min<uint32_t>(nativeWidth, 1600);
    }
    return nativeWidth;
}

uint32_t AppConfig::maxHeightForPreset(uint32_t nativeHeight) const noexcept {
    if (nativeHeight == 0) {
        nativeHeight = 1640;
    }
    switch (qualityPreset) {
        case QualityPreset::Retina:   return nativeHeight;
        case QualityPreset::Balanced: return std::min<uint32_t>(nativeHeight, 1536);
        case QualityPreset::Fast:     return std::min<uint32_t>(nativeHeight, 1112);
    }
    return nativeHeight;
}

SettingsSyncPayload AppConfig::toSyncPayload() const noexcept {
    SettingsSyncPayload p;
    p.qualityPreset = qualityPreset;
    p.codec = codec;
    p.inputMode = inputMode;
    p.squeezeAction = squeezeAction;
    p.orientationLock = orientationLock;
    p.pencilOnlyLock = pencilOnlyLock ? 1 : 0;
    p.showHud = showHud ? 1 : 0;
    p.bitrateKbps = targetBitrateKbps();
    return p;
}

std::wstring getConfigPath() {
    PWSTR base = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &base)) && base) {
        dir = std::wstring(base) + L"\\iPadLink";
        CoTaskMemFree(base);
    } else {
        dir = L".\\iPadLinkData";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\config.ini";
}

AppConfig loadConfig() {
    AppConfig cfg;
    const std::wstring path = getConfigPath();
    cfg.qualityPreset = static_cast<QualityPreset>(std::clamp(readInt(L"QualityPreset", 0, path), 0, 2));
    cfg.codec = static_cast<VideoCodec>(std::clamp(readInt(L"Codec", 1, path), 1, 2));
    cfg.inputMode = static_cast<InputMode>(std::clamp(readInt(L"InputMode", 0, path), 0, 1));
    cfg.squeezeAction = static_cast<SqueezeAction>(std::clamp(readInt(L"SqueezeAction", 0, path), 0, 2));
    cfg.orientationLock = static_cast<OrientationLock>(std::clamp(readInt(L"OrientationLock", 0, path), 0, 2));
    cfg.pencilOnlyLock = readInt(L"PencilOnlyLock", 0, path) != 0;
    cfg.showHud = readInt(L"ShowHud", 1, path) != 0;
    cfg.alwaysOnTop = readInt(L"AlwaysOnTop", 0, path) != 0;
    cfg.muted = readInt(L"Muted", 0, path) != 0;
    cfg.volume = std::clamp(static_cast<float>(readInt(L"VolumePct", 100, path)) / 100.0f, 0.0f, 1.0f);
    cfg.mapCtrlToCmd = readInt(L"MapCtrlToCmd", 1, path) != 0;
    return cfg;
}

void saveConfig(const AppConfig& cfg) {
    const std::wstring path = getConfigPath();
    writeInt(L"QualityPreset", static_cast<int>(cfg.qualityPreset), path);
    writeInt(L"Codec", static_cast<int>(cfg.codec), path);
    writeInt(L"InputMode", static_cast<int>(cfg.inputMode), path);
    writeInt(L"SqueezeAction", static_cast<int>(cfg.squeezeAction), path);
    writeInt(L"OrientationLock", static_cast<int>(cfg.orientationLock), path);
    writeInt(L"PencilOnlyLock", cfg.pencilOnlyLock ? 1 : 0, path);
    writeInt(L"ShowHud", cfg.showHud ? 1 : 0, path);
    writeInt(L"AlwaysOnTop", cfg.alwaysOnTop ? 1 : 0, path);
    writeInt(L"Muted", cfg.muted ? 1 : 0, path);
    writeInt(L"VolumePct", static_cast<int>(std::clamp(cfg.volume, 0.0f, 1.0f) * 100.0f + 0.5f), path);
    writeInt(L"MapCtrlToCmd", cfg.mapCtrlToCmd ? 1 : 0, path);
}

}  // namespace ipadlink::win
