/*
 * MK ULTRA: what its shells sound like.
 *
 * A shell in flight is heard by this PC's player from where it is: louder
 * the nearer, to the left or the right as the race's camera sees it
 * (mk_draw.cpp's Hear), higher as it closes in and lower as it goes away -
 * so one coming from behind is heard before it is seen. A hit is a short
 * burst from where it happened.
 *
 * The sounds are the mod's own, made here: the shell's a loop of a rattling
 * whirr, the hit a thump in noise. A file "mk_shell.wav" beside the settings
 * (PCM, 16 bits, mono or stereo, any rate; played as a loop) takes the
 * shell's place - a sound of the player's own choosing, never distributed.
 *
 * They are added to the console's sound where it goes out (the engine's
 * SetAudioMixer: stereo, 48 kHz, on the emulated clock), from the voices the
 * game's thread sets each frame (mk_ultra.cpp); a voice's loudness moves to
 * what was set over a few milliseconds, so nothing clicks.
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "ps2host/run.h"
#include "ps2host/settings.h"
#include "mk_ultra.h"

namespace mk {
namespace {

constexpr float kRate = 48000.0f;
constexpr int kVoices = 16;

struct Voice {
    u32 id = 0;
    bool used = false, set = false;     // (set: named in the last frame's list)
    double at = 0;                      // where in the loop, in its samples
    float left = 0, right = 0;          // as heard now
    float to_left = 0, to_right = 0, pitch = 1;
};
struct Burst {
    double at = 0;
    float left = 0, right = 0;
};

std::mutex g_lock;
Voice g_voices[kVoices];
std::vector<Burst> g_bursts;
std::vector<float> g_loop, g_hit;       // mono, -1 to 1
float g_loop_rate = kRate;              // the loop's own samples a second
bool g_ready = false;

/* A whirr that rattles: two tones a fifth apart and a band of noise, both
   beating 17 times a second. A second long, and whole in itself (every part
   a whole number of periods): it loops without a seam. */
void MakeLoop() {
    const int n = int(kRate);
    g_loop.assign(std::size_t(n), 0.0f);
    std::vector<float> noise(static_cast<std::size_t>(n));
    u32 seed = 0x1234567u;
    for (float& v : noise) {
        seed = seed * 1664525u + 1013904223u;
        v = float(seed >> 8) / float(1u << 23) - 1.0f;
    }
    // (a band of it: low-passed twice round the loop, then the slow part taken away)
    float low = 0, lower = 0;
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < n; ++i) {
            low += 0.25f * (noise[std::size_t(i)] - low);
            lower += 0.02f * (low - lower);
            if (pass) noise[std::size_t(i)] = low - lower;
        }
    for (int i = 0; i < n; ++i) {
        const float t = float(i) / kRate, turn = 6.2831853f * t;
        const float beat = 0.55f + 0.45f * std::sin(17.0f * turn);
        const float tone = 0.5f * std::sin(520.0f * turn) + 0.3f * std::sin(780.0f * turn) + 0.2f * std::sin(1040.0f * turn);
        g_loop[std::size_t(i)] = beat * (0.45f * tone + 1.6f * noise[std::size_t(i)]);
    }
    float most = 0.001f;
    for (const float v : g_loop) most = std::max(most, std::fabs(v));
    for (float& v : g_loop) v /= most;
    g_loop_rate = kRate;
}

/* A hit: a thump under a burst of noise, gone in 0.45 s. */
void MakeHit() {
    const int n = int(0.45f * kRate);
    g_hit.assign(std::size_t(n), 0.0f);
    u32 seed = 0x7654321u;
    float low = 0;
    for (int i = 0; i < n; ++i) {
        const float t = float(i) / kRate;
        seed = seed * 1664525u + 1013904223u;
        low += 0.3f * ((float(seed >> 8) / float(1u << 23) - 1.0f) - low);
        const float thump = std::sin(6.2831853f * (95.0f * t - 60.0f * t * t)) * std::exp(-9.0f * t);
        g_hit[std::size_t(i)] = 0.8f * thump + 0.9f * low * std::exp(-14.0f * t);
    }
}

/* "mk_shell.wav" beside the settings, if there is one: its first channel. */
bool ReadLoop() {
    std::string path = ps2host::SettingsPath();
    const std::size_t slash = path.find_last_of("/\\");
    path = (slash == std::string::npos ? std::string() : path.substr(0, slash + 1)) + "mk_shell.wav";
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<unsigned char> d;
    unsigned char block[4096];
    for (std::size_t got; (got = std::fread(block, 1, sizeof block, f)) > 0 && d.size() < (8u << 20);)
        d.insert(d.end(), block, block + got);
    std::fclose(f);
    const auto u16at = [&](std::size_t o) { return unsigned(d[o]) | unsigned(d[o + 1]) << 8; };
    const auto u32at = [&](std::size_t o) { return u32(u16at(o)) | u32(u16at(o + 2)) << 16; };
    if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) != 0 || std::memcmp(d.data() + 8, "WAVE", 4) != 0) return false;
    unsigned channels = 0, bits = 0, format = 0;
    u32 rate = 0;
    for (std::size_t o = 12; o + 8 <= d.size();) {
        const u32 size = u32at(o + 4);
        if (o + 8 + size > d.size()) break;
        if (std::memcmp(d.data() + o, "fmt ", 4) == 0 && size >= 16) {
            format = u16at(o + 8), channels = u16at(o + 10), rate = u32at(o + 12), bits = u16at(o + 22);
        } else if (std::memcmp(d.data() + o, "data", 4) == 0) {
            if (format != 1 || bits != 16 || channels < 1 || channels > 2 || rate < 8000 || rate > 96000) return false;
            const std::size_t frames = size / (2 * channels);
            if (frames < 64) return false;
            g_loop.resize(frames);
            for (std::size_t i = 0; i < frames; ++i)
                g_loop[i] = float(s16(u16at(o + 8 + i * 2 * channels))) / 32768.0f;
            g_loop_rate = float(rate);
            std::fprintf(stderr, "[mk] the shell's sound: %s\n", path.c_str());
            return true;
        }
        o += 8 + size + (size & 1u);
    }
    return false;
}

/* The engine's mixer: the voices and the bursts added to `frames`. */
bool Mix(short* frames, unsigned count) {
    std::lock_guard<std::mutex> hold(g_lock);
    bool any = false;
    const double size = double(g_loop.size());
    for (Voice& v : g_voices) {
        if (!v.used) continue;
        const float step_left = (v.to_left - v.left) / float(count), step_right = (v.to_right - v.right) / float(count);
        const double step = double(v.pitch) * double(g_loop_rate) / double(kRate);
        if (v.to_left > 0.0005f || v.to_right > 0.0005f || v.left > 0.0005f || v.right > 0.0005f) {
            any = true;
            for (unsigned k = 0; k < count; ++k) {
                const std::size_t i = std::size_t(v.at), j = i + 1 < g_loop.size() ? i + 1 : 0;
                const float part = float(v.at - double(i));
                const float sample = (g_loop[i] + (g_loop[j] - g_loop[i]) * part) * 32767.0f;
                v.left += step_left;
                v.right += step_right;
                frames[2 * k] = short(std::clamp(float(frames[2 * k]) + sample * v.left, -32768.0f, 32767.0f));
                frames[2 * k + 1] = short(std::clamp(float(frames[2 * k + 1]) + sample * v.right, -32768.0f, 32767.0f));
                v.at += step;
                if (v.at >= size) v.at -= size;
            }
        } else {
            v.left = v.to_left, v.right = v.to_right;
            // (silent, and its shot gone: free)
            if (!v.set) v.used = false;
        }
    }
    for (std::size_t b = 0; b < g_bursts.size();) {
        Burst& burst = g_bursts[b];
        any = true;
        for (unsigned k = 0; k < count && burst.at < double(g_hit.size()); ++k, burst.at += 1.0) {
            const float sample = g_hit[std::size_t(burst.at)] * 32767.0f;
            frames[2 * k] = short(std::clamp(float(frames[2 * k]) + sample * burst.left, -32768.0f, 32767.0f));
            frames[2 * k + 1] = short(std::clamp(float(frames[2 * k + 1]) + sample * burst.right, -32768.0f, 32767.0f));
        }
        if (burst.at >= double(g_hit.size())) g_bursts.erase(g_bursts.begin() + b);
        else ++b;
    }
    return any;
}

void Ready() {
    if (g_ready) return;
    g_ready = true;
    if (!ReadLoop()) MakeLoop();
    MakeHit();
    ps2host::SetAudioMixer(Mix);
}

/* How loud to each ear, something `distance` metres away, `pan` to the
   right (-1 to 1), of `loud` at arm's length. */
void Ears(float distance, float pan, float loud, float* left, float* right) {
    // (heard from 250 m, as near as 20 m at its loudest)
    const float gain = loud * std::clamp(20.0f / std::max(20.0f, distance), 0.0f, 1.0f) * std::clamp((250.0f - distance) / 60.0f, 0.0f, 1.0f);
    const float angle = (std::clamp(pan, -1.0f, 1.0f) + 1.0f) * 0.7853982f;
    *left = gain * std::cos(angle);
    *right = gain * std::sin(angle);
}

}  // namespace

void Sounds(const std::vector<Sound>& shells) {
    if (shells.empty() && !g_ready) return;
    Ready();
    std::lock_guard<std::mutex> hold(g_lock);
    for (Voice& v : g_voices) {
        v.set = false;
        v.to_left = v.to_right = 0;
    }
    for (const Sound& s : shells) {
        Voice* voice = nullptr;
        for (Voice& v : g_voices)
            if (v.used && v.id == s.id) voice = &v;
        if (!voice)
            for (Voice& v : g_voices)
                if (!v.used) {
                    voice = &v;
                    v = Voice{};
                    v.used = true;
                    v.id = s.id;
                    // (each its own place in the loop: two shells do not beat as one)
                    v.at = double(s.id % 1000u) / 1000.0 * double(g_loop.size());
                    break;
                }
        if (!voice) continue;
        voice->set = true;
        Ears(s.distance, s.pan, 1.0f, &voice->to_left, &voice->to_right);
        voice->pitch = std::clamp(1.0f + s.closing / 340.0f, 0.75f, 1.45f);
    }
}

void SoundHit(float distance, float pan) {
    Ready();
    std::lock_guard<std::mutex> hold(g_lock);
    if (g_bursts.size() >= 8) return;
    Burst b;
    Ears(distance, pan, 0.9f, &b.left, &b.right);
    if (b.left > 0.001f || b.right > 0.001f) g_bursts.push_back(b);
}

}  // namespace mk
