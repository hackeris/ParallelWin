#include "playback.hpp"
#include "mixer.hpp"

#include <fcntl.h>
#include <hilog/log.h>
#include <linux/futex.h>
#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <climits>
#include <memory>
#include <system_error>
#include <thread>

namespace playback {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using sound::kPeriod, sound::kRate;

void notify(std::atomic<uint32_t>& word)
{
    word.fetch_add(1);
    syscall(SYS_futex, &word, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
}

struct Output {
    sound::Shared* session = nullptr;
    OH_AudioRenderer* renderer = nullptr;
    std::atomic<bool> stopping{false}, failed{false}, paused{false};
    std::atomic<uint32_t> callbacks{0}, stopped_at{0};
    std::atomic<OH_AudioInterrupt_Hint> focus{AUDIOSTREAM_INTERRUPT_HINT_NONE};
    bool pcm16 = false; // Set before Start and kept until Release.

    ~Output()
    {
        if (session) munmap(session, sound::kSize);
    }

    bool playing() const
    {
        for (auto& s : session->streams)
            if (s.pid && s.running && !s.recording) return true;
        return false;
    }

    static OH_AudioData_Callback_Result write(OH_AudioRenderer*, void* user, void* buffer, int32_t bytes)
    {
        auto& out = *static_cast<Output*>(user);
        const int32_t frameSize = out.pcm16 ? 4 : sizeof(sound::Frame);
        if (!buffer || bytes <= 0 || bytes % frameSize) return AUDIO_DATA_CALLBACK_RESULT_INVALID;
        const auto frames = static_cast<uint32_t>(bytes / frameSize);
        if (out.stopping || out.paused || out.focus == AUDIOSTREAM_INTERRUPT_HINT_PAUSE || out.focus == AUDIOSTREAM_INTERRUPT_HINT_STOP) {
            std::memset(buffer, 0, bytes);
        } else if (!out.pcm16) {
            mix(*out.session, static_cast<sound::Frame*>(buffer), frames);
        } else {
            auto* dest = static_cast<int16_t*>(buffer);
            sound::Frame scratch[kPeriod];
            for (uint32_t i = 0; i < frames; i += kPeriod) {
                const auto n = std::min(kPeriod, frames - i);
                mix(*out.session, scratch, n);
                for (uint32_t j = 0; j < n; ++j) {
                    *dest++ = static_cast<int16_t>(scratch[j].left * 32767);
                    *dest++ = static_cast<int16_t>(scratch[j].right * 32767);
                }
            }
        }
        ++out.callbacks;
        notify(out.session->tick);
        return AUDIO_DATA_CALLBACK_RESULT_VALID;
    }

    static void error(OH_AudioRenderer*, void* user, OH_AudioStream_Result)
    {
        static_cast<Output*>(user)->failed = true;
    }

    static void interrupt(OH_AudioRenderer*, void* user, OH_AudioInterrupt_ForceType, OH_AudioInterrupt_Hint hint)
    {
        // The system owns ducking and device volume. Control operations run
        // on the worker, never on a callback or the display event loop.
        auto& out = *static_cast<Output*>(user);
        if (hint == AUDIOSTREAM_INTERRUPT_HINT_STOP) out.stopped_at = out.session->wake.load();
        if (hint == AUDIOSTREAM_INTERRUPT_HINT_PAUSE || hint == AUDIOSTREAM_INTERRUPT_HINT_RESUME ||
            hint == AUDIOSTREAM_INTERRUPT_HINT_STOP) out.focus = hint;
    }

    void close_renderer()
    {
        if (!renderer) return;
        OH_AudioRenderer_Stop(renderer);
        OH_AudioRenderer_Release(renderer);
        renderer = nullptr;
        session->latency = 0;
    }

    bool open(bool s16)
    {
        OH_AudioStreamBuilder* builder = nullptr;
        if (OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER) != AUDIOSTREAM_SUCCESS) return false;
        pcm16 = s16;
        failed = false;
        if (!s16) OH_AudioStreamBuilder_SetLatencyMode(builder, AUDIOSTREAM_LATENCY_MODE_FAST);
        OH_AudioStreamBuilder_SetFrameSizeInCallback(builder, kPeriod);
        const bool ready =
            OH_AudioStreamBuilder_SetSamplingRate(builder, kRate) == AUDIOSTREAM_SUCCESS &&
            OH_AudioStreamBuilder_SetChannelCount(builder, 2) == AUDIOSTREAM_SUCCESS &&
            OH_AudioStreamBuilder_SetSampleFormat(builder, s16 ? AUDIOSTREAM_SAMPLE_S16LE : AUDIOSTREAM_SAMPLE_F32LE) == AUDIOSTREAM_SUCCESS &&
            OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW) == AUDIOSTREAM_SUCCESS &&
            OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_MUSIC) == AUDIOSTREAM_SUCCESS &&
            OH_AudioStreamBuilder_SetRendererWriteDataCallback(builder, write, this) == AUDIOSTREAM_SUCCESS &&
            OH_AudioStreamBuilder_SetRendererInterruptCallback(builder, interrupt, this) == AUDIOSTREAM_SUCCESS &&
            OH_AudioStreamBuilder_SetRendererErrorCallback(builder, error, this) == AUDIOSTREAM_SUCCESS &&
            OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer) == AUDIOSTREAM_SUCCESS;
        OH_AudioStreamBuilder_Destroy(builder);
        if (!ready || !renderer || OH_AudioRenderer_Start(renderer) != AUDIOSTREAM_SUCCESS) {
            close_renderer();
            return false;
        }
        session->latency = kPeriod * 2;
        return true;
    }

    void update_latency()
    {
        int64_t written = 0, played = 0, time = 0;
        if (OH_AudioRenderer_GetFramesWritten(renderer, &written) == AUDIOSTREAM_SUCCESS &&
            OH_AudioRenderer_GetTimestamp(renderer, CLOCK_MONOTONIC, &played, &time) == AUDIOSTREAM_SUCCESS &&
            played >= 0 && written >= played && written - played <= kRate)
            session->latency = static_cast<uint32_t>(written - played);
    }

    void run()
    {
        auto last = Clock::now(), retry = last, progress = last, deadline = last;
        uint32_t count = 0;
        bool pacing = false, logged = false;
        while (!stopping) {
            const uint32_t seen = session->wake;
            const auto now = Clock::now();
            const bool active = playing();
            if (active) last = now;
            if (!active && now - last >= 2s) break;
            auto hint = focus.load();
            // A forced stop lasts until a guest makes a new Start request.
            if (hint == AUDIOSTREAM_INTERRUPT_HINT_STOP && seen != stopped_at &&
                focus.compare_exchange_strong(hint, AUDIOSTREAM_INTERRUPT_HINT_NONE)) hint = AUDIOSTREAM_INTERRUPT_HINT_NONE;
            if (renderer && !paused && hint == AUDIOSTREAM_INTERRUPT_HINT_PAUSE) {
                paused = true;
                OH_AudioRenderer_Pause(renderer);
            }
            if (renderer && paused && hint == AUDIOSTREAM_INTERRUPT_HINT_RESUME) {
                if (OH_AudioRenderer_Start(renderer) != AUDIOSTREAM_SUCCESS) failed = true;
                paused = false;
                progress = now;
            }
            if (renderer && !paused && callbacks != count) {
                count = callbacks;
                progress = now;
                update_latency();
                if (!logged) {
                    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "ParallelWin", "OHAudio playback %{public}s, %{public}u callbacks",
                                 pcm16 ? "S16" : "F32", count);
                    logged = true;
                }
            }
            if (renderer && (failed || hint == AUDIOSTREAM_INTERRUPT_HINT_STOP || (!paused && now - progress > 1s))) {
                close_renderer();
                paused = false;
                retry = now + 2s;
            }
            if (active && !renderer && now >= retry && hint != AUDIOSTREAM_INTERRUPT_HINT_STOP &&
                hint != AUDIOSTREAM_INTERRUPT_HINT_PAUSE) {
                if (!open(false) && !open(true)) retry = now + 2s;
                progress = Clock::now();
            }
            auto wait = std::chrono::nanoseconds(100ms);
            if (active && (!renderer || paused)) {
                // Keep guest clocks and buffer completion moving while the
                // host is interrupted, disconnected or busy changing route.
                if (!pacing || deadline + 200ms < now) deadline = now;
                pacing = true;
                while (deadline <= now) {
                    sound::Frame scratch[kPeriod];
                    mix(*session, scratch, kPeriod);
                    notify(session->tick);
                    deadline += std::chrono::nanoseconds(uint64_t(kPeriod) * 1000000000 / kRate);
                }
                wait = deadline - Clock::now();
            } else {
                pacing = false;
            }
            if (wait <= 0ns || stopping) continue;
            const timespec timeout{0, static_cast<long>(wait.count())};
            syscall(SYS_futex, &session->wake, FUTEX_WAIT, seen, &timeout, nullptr, 0);
        }
        close_renderer();
        session->peak[0] = session->peak[1] = 0;
        session->alive = 0;
        // A new stream may have started between the idle check and this
        // handoff, or the display socket may already have reconnected.
        if (playing()) session->wanted = 1;
    }
};

std::weak_ptr<Output> current;
}

void attach(int fd)
{
    // OHOS may deny fstat on the kernel's memfd. Check its real extent
    // before mapping the rings, just as for a shared desktop frame.
    struct stat info{};
    off_t size = -1;
    if (fstat(fd, &info) == 0) size = info.st_size;
    else if (errno == EACCES && fcntl(fd, F_GET_SEALS) >= 0) size = lseek(fd, 0, SEEK_END);
    const bool valid = size == static_cast<off_t>(sound::kSize);
    void* memory = valid ? mmap(nullptr, sound::kSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    close(fd);
    if (memory == MAP_FAILED) return;
    auto output = std::make_shared<Output>();
    output->session = static_cast<sound::Shared*>(memory);
    if (output->session->alive.exchange(1)) return;
    output->session->wanted = 0;
    try {
        std::thread([output] { output->run(); }).detach();
        current = output;
    } catch (const std::system_error&) {
        output->session->alive = 0;
        output->session->wanted = 1;
    }
}

void detach()
{
    if (const auto output = current.lock()) {
        output->stopping = true;
        notify(output->session->wake);
    }
    current.reset();
}
}
