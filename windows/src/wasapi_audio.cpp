#include "wasapi_audio.hpp"
#include "logger.hpp"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <avrt.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

namespace ipadlink::win {

namespace {
constexpr const char* kTag = "wasapi";
// 60ms jitter ring at 48 kHz stereo = 2880 frames = 5760 int16 samples.
constexpr size_t kMaxLatencyMs = 60;
}  // namespace

WasapiAudio::~WasapiAudio() {
    stop();
}

bool WasapiAudio::start(uint32_t sampleRate, uint16_t channels) {
    if (running_.exchange(true)) {
        return true;
    }
    sampleRate_ = sampleRate ? sampleRate : 48000;
    channels_ = channels ? channels : 2;
    const size_t capacity = (static_cast<size_t>(sampleRate_) * kMaxLatencyMs / 1000) * channels_;
    {
        std::lock_guard<std::mutex> lock(ringMutex_);
        ring_.assign(capacity, 0);
        readPos_ = 0;
        writePos_ = 0;
        bufferedSamples_ = 0;
    }
    thread_ = std::thread([this]() { audioThreadMain(); });
    return true;
}

void WasapiAudio::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    std::lock_guard<std::mutex> lock(ringMutex_);
    ring_.clear();
    bufferedSamples_ = 0;
    readPos_ = 0;
    writePos_ = 0;
}

void WasapiAudio::setVolume(float volume) noexcept {
    volume_.store(std::clamp(volume, 0.0f, 1.0f));
}

void WasapiAudio::setMuted(bool muted) noexcept {
    muted_.store(muted);
}

void WasapiAudio::pushPcm16(std::span<const uint8_t> pcmBytes, uint32_t sampleRate, uint16_t channels) {
    if (!running_.load() || pcmBytes.size() < 2 || channels == 0) {
        return;
    }
    (void)sampleRate;  // Broadcast extension normalizes to 48 kHz stereo int16 LE.
    const size_t inSamples = pcmBytes.size() / sizeof(int16_t);
    const auto* src = reinterpret_cast<const int16_t*>(pcmBytes.data());

    std::lock_guard<std::mutex> lock(ringMutex_);
    if (ring_.empty()) {
        return;
    }
    const size_t cap = ring_.size();
    for (size_t i = 0; i < inSamples; ++i) {
        if (bufferedSamples_ >= cap) {
            // Drop oldest sample to preserve low audio latency.
            readPos_ = (readPos_ + 1) % cap;
            --bufferedSamples_;
        }
        ring_[writePos_] = src[i];
        writePos_ = (writePos_ + 1) % cap;
        ++bufferedSamples_;
    }
}

void WasapiAudio::audioThreadMain() {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    DWORD taskIdx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    Microsoft::WRL::ComPtr<IMMDevice> device;
    Microsoft::WRL::ComPtr<IAudioClient> client;
    Microsoft::WRL::ComPtr<IAudioRenderClient> render;
    HANDLE eventHandle = nullptr;

    do {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(&enumerator)))) {
            IL_LOG_WARN(kTag, "IMMDeviceEnumerator creation failed.");
            break;
        }
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
            IL_LOG_WARN(kTag, "No default audio playback device found.");
            break;
        }
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(client.GetAddressOf())))) {
            IL_LOG_WARN(kTag, "IAudioClient activation failed.");
            break;
        }

        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = channels_;
        wfx.nSamplesPerSec = sampleRate_;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * (wfx.wBitsPerSample / 8));
        wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

        const REFERENCE_TIME bufferDuration = 20 * 10000;  // 20 ms
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferDuration, 0, &wfx, nullptr))) {
            IL_LOG_WARN(kTag, "IAudioClient::Initialize failed.");
            break;
        }

        eventHandle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!eventHandle || FAILED(client->SetEventHandle(eventHandle))) {
            IL_LOG_WARN(kTag, "IAudioClient::SetEventHandle failed.");
            break;
        }

        UINT32 bufferFrames = 0;
        if (FAILED(client->GetBufferSize(&bufferFrames)) ||
            FAILED(client->GetService(IID_PPV_ARGS(&render)))) {
            break;
        }

        if (FAILED(client->Start())) {
            break;
        }

        IL_LOG_INFO(kTag, "WASAPI audio playback started (" + std::to_string(sampleRate_) +
                              "Hz, " + std::to_string(channels_) + "ch).");

        while (running_.load()) {
            DWORD waitRes = WaitForSingleObject(eventHandle, 50);
            if (waitRes != WAIT_OBJECT_0 && waitRes != WAIT_TIMEOUT) {
                break;
            }
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) {
                break;
            }
            const UINT32 availFrames = (bufferFrames > padding) ? (bufferFrames - padding) : 0;
            if (availFrames == 0) {
                continue;
            }

            BYTE* outData = nullptr;
            if (FAILED(render->GetBuffer(availFrames, &outData)) || !outData) {
                continue;
            }
            auto* dst = reinterpret_cast<int16_t*>(outData);
            const size_t totalSamples = static_cast<size_t>(availFrames) * channels_;
            const float gain = muted_.load() ? 0.0f : volume_.load();

            {
                std::lock_guard<std::mutex> lock(ringMutex_);
                const size_t cap = ring_.size();
                for (size_t i = 0; i < totalSamples; ++i) {
                    if (bufferedSamples_ > 0 && cap > 0) {
                        const float s = static_cast<float>(ring_[readPos_]) * gain;
                        dst[i] = static_cast<int16_t>(std::clamp(s, -32768.0f, 32767.0f));
                        readPos_ = (readPos_ + 1) % cap;
                        --bufferedSamples_;
                    } else {
                        dst[i] = 0;
                    }
                }
            }

            render->ReleaseBuffer(availFrames, 0);
        }

        client->Stop();
    } while (false);

    if (eventHandle) {
        CloseHandle(eventHandle);
    }
    if (mmcss) {
        AvRevertMmThreadCharacteristics(mmcss);
    }
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

}  // namespace ipadlink::win
