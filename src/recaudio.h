// Sound for the screen recorder: what the PC plays (WASAPI loopback) and the microphone, mixed into one
// 48 kHz stereo 16-bit stream that follows the recording's clock. Used only on the recorder's worker thread.
#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace recorder {

constexpr int kAudioRate = 48000;

enum class AudioState { Off, Ok, Failed };

// One device. Opened only while it is switched on, so the microphone isn't in use otherwise.
struct AudioSource {
    bool loopback = false;
    std::atomic<bool> on{ false };
    std::atomic<AudioState> state{ AudioState::Off };
    std::atomic<int> level{ 0 };      // recent peak, 0..32767
    std::atomic<bool> heard{ false }; // worked at some time during the recording

    Microsoft::WRL::ComPtr<IAudioClient> client;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> capture;
    std::wstring id;
    ULONGLONG checkAt = 0;
    LONGLONG next = -1;               // where the next packet belongs, in frames of the recording (-1: by its time)

    void Close() {
        if (client) client->Stop();
        capture.Reset();
        client.Reset();
        next = -1;
        level = 0;
    }
};

class AudioMixer {
public:
    AudioSource system, mic;

    AudioMixer() { system.loopback = true; }
    ~AudioMixer() { Close(); }

    void Close() {
        system.Close();
        mic.Close();
        devices_.Reset();
    }

    // Takes in what has arrived. `origin` is the time (100 ns, performance counter) of the recording's start,
    // pauses added. Only frames from `first` up to `end` (frames of the recording) are kept.
    void Collect(LONGLONG origin, LONGLONG first, LONGLONG end) {
        Collect(system, origin, std::max(first, base_), end);
        Collect(mic, origin, std::max(first, base_), end);
    }
    void Discard() { Collect(0, 0, 0); }

    // The time jumped (after a pause): place the next packets by their own time.
    void Resync() { system.next = mic.next = -1; }

    LONGLONG Written() const { return base_; }

    // Removes the mixed frames up to `end`, filled up with silence.
    void Take(LONGLONG end, std::vector<int16_t>& out) {
        const size_t n = static_cast<size_t>(std::max<LONGLONG>(0, end - base_)) * 2;
        out.assign(n, 0);
        const size_t have = std::min(n, mix_.size());
        for (size_t i = 0; i < have; ++i) out[i] = static_cast<int16_t>(std::clamp(mix_[i], -32768, 32767));
        mix_.erase(mix_.begin(), mix_.begin() + static_cast<ptrdiff_t>(have));
        base_ += static_cast<LONGLONG>(n / 2);
    }

private:
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devices_;
    std::vector<int32_t> mix_;  // interleaved stereo, starting at frame base_
    LONGLONG base_ = 0;

    static std::wstring DeviceId(IMMDevice* d) {
        LPWSTR p = nullptr;
        std::wstring s;
        if (SUCCEEDED(d->GetId(&p)) && p) s = p;
        CoTaskMemFree(p);
        return s;
    }

    HRESULT Open(AudioSource& a, IMMDevice* dev) {
        HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &a.client);
        if (FAILED(hr)) return hr;
        WAVEFORMATEX f{};
        f.wFormatTag = WAVE_FORMAT_PCM;
        f.nChannels = 2;
        f.nSamplesPerSec = kAudioRate;
        f.wBitsPerSample = 16;
        f.nBlockAlign = 4;
        f.nAvgBytesPerSec = kAudioRate * 4;
        const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                            (a.loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
        // Two seconds of buffer, in case the video encoder holds up the thread.
        hr = a.client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 20000000, 0, &f, nullptr);
        if (SUCCEEDED(hr)) hr = a.client->GetService(IID_PPV_ARGS(&a.capture));
        if (SUCCEEDED(hr)) hr = a.client->Start();
        return hr;
    }

    // Opens, closes or replaces the device: it may be switched on or off, unplugged, or no longer the default.
    void Update(AudioSource& a) {
        if (!a.on) {
            if (a.client) a.Close();
            a.state = AudioState::Off;
            a.checkAt = 0;
            return;
        }
        const ULONGLONG now = GetTickCount64();
        if (now < a.checkAt) return;
        a.checkAt = now + 2000;
        Microsoft::WRL::ComPtr<IMMDevice> dev;
        HRESULT hr = devices_ ? S_OK : CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices_));
        if (SUCCEEDED(hr)) hr = devices_->GetDefaultAudioEndpoint(a.loopback ? eRender : eCapture, eConsole, &dev);
        if (SUCCEEDED(hr)) {
            const std::wstring id = DeviceId(dev.Get());
            if (a.client && id == a.id) return;
            a.Close();
            a.id = id;
            hr = Open(a, dev.Get());
        }
        if (FAILED(hr)) a.Close();
        else a.heard = true;
        a.state = SUCCEEDED(hr) ? AudioState::Ok : AudioState::Failed;
    }

    void Collect(AudioSource& a, LONGLONG origin, LONGLONG first, LONGLONG end) {
        Update(a);
        if (!a.capture) return;
        int peak = 0;
        for (;;) {
            UINT32 frames = 0;
            HRESULT hr = a.capture->GetNextPacketSize(&frames);
            if (SUCCEEDED(hr) && frames == 0) break;
            BYTE* data = nullptr;
            DWORD flags = 0;
            UINT64 time = 0;
            if (SUCCEEDED(hr)) hr = a.capture->GetBuffer(&data, &frames, &flags, nullptr, &time);
            if (FAILED(hr)) {  // e.g. unplugged: look for another device shortly
                a.Close();
                a.state = AudioState::Failed;
                a.checkAt = GetTickCount64() + 300;
                break;
            }
            if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
            const int16_t* px = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr : reinterpret_cast<const int16_t*>(data);
            if (!(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || a.next < 0) {
                // Packets normally follow each other without a gap. The device's clock differs slightly from ours:
                // correct that a frame at a time, which can't be heard. A real gap shows as a bigger difference.
                const LONGLONG at = (static_cast<LONGLONG>(time) - origin) * (kAudioRate / 100) / 100000;
                const LONGLONG off = at - a.next;
                if (a.next < 0 || std::llabs(off) > kAudioRate / 20) a.next = at;
                else if (off > kAudioRate / 400) ++a.next;
                else if (off < -kAudioRate / 400) --a.next;
            }
            if (px) {
                for (UINT32 i = 0; i < frames * 2; ++i) peak = std::max(peak, std::abs(static_cast<int>(px[i])));
                const LONGLONG from = std::max(a.next, first), to = std::min(a.next + frames, end);
                if (from < to) {
                    const size_t need = static_cast<size_t>(to - base_) * 2;
                    if (mix_.size() < need) mix_.resize(need, 0);
                    const int16_t* src = px + (from - a.next) * 2;
                    int32_t* dst = mix_.data() + (from - base_) * 2;
                    for (LONGLONG i = 0; i < (to - from) * 2; ++i) dst[i] += src[i];
                }
            }
            a.next += frames;
            a.capture->ReleaseBuffer(frames);
        }
        a.level = std::max(peak, a.level * 3 / 4);
    }
};

}  // namespace recorder
