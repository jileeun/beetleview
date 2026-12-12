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
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace recorder {

constexpr int kAudioRate = 48000;

enum class AudioState { Off, Ok, Failed };

// A device being opened on a thread of its own: that can take seconds (Bluetooth), and the video must not wait.
struct AudioOpening {
    Microsoft::WRL::ComPtr<IAudioClient> client;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> capture;
    std::wstring id;
    bool same = false;  // the default device is still the one in use
    HRESULT hr = E_FAIL;
    std::atomic<bool> done{ false };
};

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
    std::shared_ptr<AudioOpening> opening;
    ULONGLONG checkAt = 0, adjustAt = 0;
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
        system.opening.reset();
        mic.opening.reset();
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
    std::vector<int32_t> mix_;  // interleaved stereo, starting at frame base_
    LONGLONG base_ = 0;

    // Performance counter in 100 ns, as the devices count it.
    static LONGLONG Now() {
        LARGE_INTEGER c, f;
        QueryPerformanceCounter(&c);
        QueryPerformanceFrequency(&f);
        return c.QuadPart / f.QuadPart * 10000000LL + c.QuadPart % f.QuadPart * 10000000LL / f.QuadPart;
    }

    static HRESULT Open(AudioOpening& o, bool loopback, const std::wstring& current) {
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devices;
        Microsoft::WRL::ComPtr<IMMDevice> dev;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices));
        if (SUCCEEDED(hr)) hr = devices->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, &dev);
        if (FAILED(hr)) return hr;
        LPWSTR id = nullptr;
        if (SUCCEEDED(dev->GetId(&id)) && id) o.id = id;
        CoTaskMemFree(id);
        o.same = !current.empty() && o.id == current;
        if (o.same) return S_OK;

        hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &o.client);
        if (FAILED(hr)) return hr;
        WAVEFORMATEX f{};
        f.wFormatTag = WAVE_FORMAT_PCM;
        f.nChannels = 2;
        f.nSamplesPerSec = kAudioRate;
        f.wBitsPerSample = 16;
        f.nBlockAlign = 4;
        f.nAvgBytesPerSec = kAudioRate * 4;
        const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                            (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
        // Two seconds of buffer, in case the video encoder holds up the worker thread.
        hr = o.client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 20000000, 0, &f, nullptr);
        if (SUCCEEDED(hr)) hr = o.client->GetService(IID_PPV_ARGS(&o.capture));
        if (SUCCEEDED(hr)) hr = o.client->Start();
        return hr;
    }

    // Opens, closes or replaces the device: it may be switched on or off, unplugged, or no longer the default.
    void Update(AudioSource& a) {
        if (!a.on) {
            if (a.client) a.Close();
            a.opening.reset();  // if it is still at it, the thread drops what it opened
            a.state = AudioState::Off;
            a.checkAt = 0;
            return;
        }
        const ULONGLONG now = GetTickCount64();
        if (a.opening) {
            if (!a.opening->done) return;
            const std::shared_ptr<AudioOpening> o = std::move(a.opening);
            a.opening.reset();
            a.checkAt = now + 2000;
            if (SUCCEEDED(o->hr) && o->same && a.client) return;
            a.Close();
            if (SUCCEEDED(o->hr) && !o->same) {
                a.client = o->client;
                a.capture = o->capture;
                a.id = o->id;
                a.heard = true;
                a.state = AudioState::Ok;
            } else {
                a.state = AudioState::Failed;
            }
            return;
        }
        if (now < a.checkAt) return;
        auto o = std::make_shared<AudioOpening>();
        a.opening = o;
        try {
            std::thread([o, loopback = a.loopback, current = a.client ? a.id : std::wstring()]() mutable {
                const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
                o->hr = Open(*o, loopback, current);
                o->done = true;
                o.reset();  // before CoUninitialize, in case nobody wants it any more
                if (com) CoUninitialize();
            }).detach();
        } catch (const std::system_error&) {
            o->done = true;
        }
    }

    // Adds `n` frames to the mix at frame `at` of the recording, as far as they lie within [first, end).
    void Add(const int16_t* px, LONGLONG at, LONGLONG n, LONGLONG first, LONGLONG end) {
        const LONGLONG from = std::max(at, first), to = std::min(at + n, end);
        if (from >= to) return;
        const size_t need = static_cast<size_t>(to - base_) * 2;
        if (mix_.size() < need) mix_.resize(need, 0);
        const int16_t* src = px + (from - at) * 2;
        int32_t* dst = mix_.data() + (from - base_) * 2;
        for (LONGLONG i = 0; i < (to - from) * 2; ++i) dst[i] += src[i];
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
            // Packets normally follow each other without a gap. The device's clock differs slightly from ours: correct
            // that now and then by leaving out or repeating a single frame, which can't be heard. A real gap shows as
            // a bigger difference. Some drivers give no usable time: then it only counts from the arrival of the first.
            const bool timed = !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
            int skip = 0;
            if (timed || a.next < 0) {
                const LONGLONG when = timed ? static_cast<LONGLONG>(time) : Now() - frames * 10000000LL / kAudioRate;
                const LONGLONG at = (when - origin) * (kAudioRate / 100) / 100000;
                const LONGLONG off = at - a.next;
                const ULONGLONG tick = GetTickCount64();
                if (a.next < 0 || std::llabs(off) > kAudioRate / 20) {
                    a.next = at;
                } else if (std::llabs(off) > kAudioRate / 200 && tick >= a.adjustAt) {
                    a.adjustAt = tick + 100;
                    if (off < 0) {
                        skip = 1;
                    } else {
                        if (px) Add(px, a.next, 1, first, end);
                        ++a.next;
                    }
                }
            }
            if (px) {
                for (UINT32 i = 0; i < frames * 2; ++i) peak = std::max(peak, std::abs(static_cast<int>(px[i])));
                Add(px + skip * 2, a.next, static_cast<LONGLONG>(frames) - skip, first, end);
            }
            a.next += static_cast<LONGLONG>(frames) - skip;
            a.capture->ReleaseBuffer(frames);
        }
        a.level = std::max(peak, a.level * 3 / 4);
    }
};

}  // namespace recorder
