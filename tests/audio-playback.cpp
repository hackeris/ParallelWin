// zig c++ -target aarch64-windows-gnu -std=c++20 -fms-extensions -O2 tests/audio-playback.cpp -o playback.exe -lole32 -luuid -lwinmm
// x86_64-windows-gnu and x86-windows-gnu exercise the same APIs through emulation.
// Play a sub-audible test signal. Do not request capture or change any volume.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <initguid.h>
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>

#include <algorithm>
#include <cstdio>

namespace {
template<class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    void** put() { return reinterpret_cast<void**>(&p); }
};

struct Event {
    HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~Event() { if (handle) CloseHandle(handle); }
};

bool fail(const char* expr, unsigned long hr)
{
    std::printf("AUDIO_PLAYBACK_FAIL %s result=%08lx\n", expr, hr);
    return false;
}
#define CHECK(expr) do { HRESULT result = (expr); if (FAILED(result)) return fail(#expr, result); } while (0)
#define VERIFY(expr) do { if (!(expr)) return fail(#expr, GetLastError()); } while (0)
#define WAVE(expr) do { MMRESULT result = (expr); if (result) return fail(#expr, result); } while (0)

bool wasapi()
{
    Com<IMMDeviceEnumerator> devices;
    Com<IMMDeviceCollection> inputs, outputs;
    Com<IMMDevice> mic, speakers;
    CHECK(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), devices.put()));
    CHECK(devices->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &inputs.p));
    CHECK(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &outputs.p));
    UINT in = ~0u, out = 0;
    CHECK(inputs->GetCount(&in));
    CHECK(outputs->GetCount(&out));
    const HRESULT capture = devices->GetDefaultAudioEndpoint(eCapture, eConsole, &mic.p);
    const UINT waveIn = waveInGetNumDevs(), waveOut = waveOutGetNumDevs();
    std::printf("Endpoints WASAPI=%u/%u WinMM=%u/%u default_capture=%08lx\n", out, in, waveOut, waveIn,
                static_cast<unsigned long>(capture));
    VERIFY(!in && out == 1 && !waveIn && waveOut == 1 && !mic.p && capture == HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
    CHECK(devices->GetDefaultAudioEndpoint(eRender, eConsole, &speakers.p));
    Event ready;
    Com<IAudioClient> client;
    CHECK(speakers->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.put()));
    WAVEFORMATEX* format = nullptr;
    CHECK(client->GetMixFormat(&format));
    VERIFY(format->nSamplesPerSec == 48000 && format->nChannels == 2 && format->wBitsPerSample == 32);
    const HRESULT init = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, format, nullptr);
    CoTaskMemFree(format);
    CHECK(init);
    CHECK(client->SetEventHandle(ready.handle));
    Com<IAudioRenderClient> render;
    Com<IAudioClock> clock;
    CHECK(client->GetService(__uuidof(IAudioRenderClient), render.put()));
    CHECK(client->GetService(__uuidof(IAudioClock), clock.put()));
    UINT32 capacity = 0, submitted = 0;
    constexpr UINT32 frames = 24000;
    CHECK(client->GetBufferSize(&capacity));
    VERIFY(capacity > 0);
    const DWORD start = GetTickCount();
    CHECK(client->Start());
    while (submitted < frames) {
        VERIFY(GetTickCount() - start < 7000);
        VERIFY(WaitForSingleObject(ready.handle, 3000) == WAIT_OBJECT_0);
        UINT32 padding = 0;
        CHECK(client->GetCurrentPadding(&padding));
        VERIFY(padding <= capacity);
        const UINT32 count = std::min(capacity - padding, frames - submitted);
        if (!count) continue;
        BYTE* data = nullptr;
        CHECK(render->GetBuffer(count, &data));
        auto* samples = reinterpret_cast<float*>(data);
        for (UINT32 j = 0; j < count; ++j) {
            samples[2 * j] = ((submitted + j) & 1) ? 0.00005f : -0.00005f;
            samples[2 * j + 1] = -samples[2 * j];
        }
        CHECK(render->ReleaseBuffer(count, 0));
        submitted += count;
    }
    UINT32 padding = 1;
    do {
        CHECK(client->GetCurrentPadding(&padding));
        VERIFY(GetTickCount() - start < 7000);
        if (padding) Sleep(2);
    } while (padding);
    const DWORD elapsed = GetTickCount() - start;
    CHECK(client->Stop());
    UINT64 at = 0, rate = 0;
    CHECK(clock->GetPosition(&at, nullptr));
    CHECK(clock->GetFrequency(&rate));
    std::printf("WASAPI 48000 Hz stereo float 500ms elapsed=%lu clock=%llu/%llu\n", elapsed, at, rate);
    VERIFY(rate && at * 100 >= rate * 49 && at * 100 <= rate * 51 && elapsed >= 400);
    CHECK(client->Reset());
    CHECK(clock->GetPosition(&at, nullptr));
    VERIFY(at == 0);
    return true;
}

bool winmm()
{
    WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 24000, 48000, 2, 16, 0};
    Event ready;
    HWAVEOUT output = nullptr;
    WAVE(waveOutOpen(&output, WAVE_MAPPER, &format, reinterpret_cast<DWORD_PTR>(ready.handle), 0, CALLBACK_EVENT));
    static short pcm[6000];
    for (int i = 0; i < 6000; ++i) pcm[i] = (i & 1) ? -1 : 1;
    WAVEHDR header{};
    header.lpData = reinterpret_cast<char*>(pcm);
    header.dwBufferLength = sizeof pcm;
    WAVE(waveOutPrepareHeader(output, &header, sizeof header));
    const DWORD start = GetTickCount();
    WAVE(waveOutWrite(output, &header, sizeof header));
    while (!(header.dwFlags & WHDR_DONE)) {
        VERIFY(GetTickCount() - start < 7000);
        VERIFY(WaitForSingleObject(ready.handle, 3000) == WAIT_OBJECT_0);
    }
    const DWORD elapsed = GetTickCount() - start;
    WAVE(waveOutUnprepareHeader(output, &header, sizeof header));
    WAVE(waveOutClose(output));
    std::printf("WinMM 24000 Hz mono S16 250ms elapsed=%lu\n", elapsed);
    VERIFY(elapsed >= 180);
    return true;
}
}

int main()
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
    const bool first = wasapi();
    if (first) Sleep(2500); // Let an idle renderer shut down. WinMM must bring it back.
    const bool ok = first && winmm();
    CoUninitialize();
    if (ok) std::puts("AUDIO_PLAYBACK_OK");
    return ok ? 0 : 1;
}
