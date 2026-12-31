#pragma once

#include "sound.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace playback {
inline float read_float(const std::atomic<uint32_t>& word)
{
    return std::bit_cast<float>(word.load(std::memory_order_relaxed));
}

// All guests submit stereo float PCM in the same clock domain. Mix directly
// from their rings. A late producer contributes silence without losing a frame.
inline void mix(sound::Shared& session, sound::Frame* out, uint32_t frames)
{
    std::memset(out, 0, sizeof(*out) * frames);
    for (uint32_t i = 0; i < sound::kStreams; ++i) {
        auto& stream = session.streams[i];
        if (!stream.pid || !stream.running || stream.recording) continue;
        const uint32_t generation = stream.restart;
        uint64_t read = stream.read;
        const uint64_t written = stream.written;
        const uint32_t count = written > read ? std::min<uint64_t>(written - read, frames) : 0;
        const auto* in = sound::ring(&session, i);
        const float left = read_float(stream.gain[0]), right = read_float(stream.gain[1]);
        float peak[2]{};
        for (uint32_t j = 0; j < count; ++j) {
            const auto& frame = in[(read + j) % sound::kRingFrames];
            peak[0] = std::max(peak[0], std::fabs(frame.left));
            peak[1] = std::max(peak[1], std::fabs(frame.right));
            out[j].left += frame.left * left;
            out[j].right += frame.right * right;
        }
        for (int c = 0; c < 2; ++c) stream.peak[c] = std::bit_cast<uint32_t>(peak[c]);
        // A reset can move the read cursor back while we consume this period.
        if (count && generation == stream.restart && stream.running)
            stream.read.compare_exchange_strong(read, read + count);
    }
    const float master = session.mute ? 0 : read_float(session.gain);
    float peak[2]{};
    for (uint32_t j = 0; j < frames; ++j) {
        auto sample = [master](float v) {
            const float scaled = v * master;
            return std::isfinite(scaled) ? std::clamp(scaled, -1.0f, 1.0f) : 0.0f;
        };
        out[j].left = sample(out[j].left);
        out[j].right = sample(out[j].right);
        peak[0] = std::max(peak[0], std::fabs(out[j].left));
        peak[1] = std::max(peak[1], std::fabs(out[j].right));
    }
    for (int c = 0; c < 2; ++c) session.peak[c] = std::bit_cast<uint32_t>(peak[c]);
}
}
