#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace ipadlink::win {

// Event-driven low-latency WASAPI shared-mode PCM playback (48 kHz, 16-bit LE, stereo).
class WasapiAudio {
public:
    WasapiAudio() = default;
    ~WasapiAudio();

    WasapiAudio(const WasapiAudio&) = delete;
    WasapiAudio& operator=(const WasapiAudio&) = delete;

    bool start(uint32_t sampleRate = 48000, uint16_t channels = 2);
    void stop();

    void pushPcm16(std::span<const uint8_t> pcmBytes, uint32_t sampleRate, uint16_t channels);
    void setVolume(float volume) noexcept;  // 0.0 .. 1.0
    void setMuted(bool muted) noexcept;
    [[nodiscard]] float volume() const noexcept { return volume_.load(); }
    [[nodiscard]] bool isMuted() const noexcept { return muted_.load(); }

private:
    void audioThreadMain();

    std::atomic<bool> running_{false};
    std::atomic<float> volume_{1.0f};
    std::atomic<bool> muted_{false};
    uint32_t sampleRate_ = 48000;
    uint16_t channels_ = 2;

    std::mutex ringMutex_;
    std::vector<int16_t> ring_;
    size_t readPos_ = 0;
    size_t writePos_ = 0;
    size_t bufferedSamples_ = 0;

    std::thread thread_;
};

}  // namespace ipadlink::win
