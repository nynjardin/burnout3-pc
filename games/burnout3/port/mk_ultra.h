/*
 * MK ULTRA's parts (mk_ultra.cpp: the shots and the item boxes; mk_track.cpp:
 * the race's road; mk_draw.cpp: what is drawn over the race's picture).
 */

#pragma once

#include <cmath>
#include <cstring>
#include <vector>

#include "ps2host/host.h"
#include "ps2host/run.h"

namespace mk {

struct Vec {
    float x = 0, y = 0, z = 0;
};
inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Length(Vec a) { return std::sqrt(Dot(a, a)); }
inline Vec Unit(Vec a) {
    const float l = Length(a);
    return l > 1e-4f ? a * (1.0f / l) : Vec{0, 0, 1};
}
inline Vec Flat(Vec a) { return {a.x, 0, a.z}; }

inline float F32(u32 a) {
    const u32 b = generated::ReadU32(a);
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
inline void WriteF32(u32 a, float f) {
    u32 b;
    std::memcpy(&b, &f, 4);
    generated::Write32(a, b);
}
inline Vec Vec3(u32 a) { return {F32(a), F32(a + 4), F32(a + 8)}; }
inline bool InRam(u32 a) { return a >= 0x00100000u && a < 0x02000000u - 0x3000u && (a & 3u) == 0; }

// ------------------------------------------------------------ the road (mk_track.cpp)

/* A place on the road: how far along it, in sections (the whole part the
   section, the rest how far to the next), and how far across, in metres from
   its middle (negative towards one edge, positive towards the other). */
struct RoadPlace {
    float along = 0, across = 0;
};

/* The race's road read from the game's memory (again if it changed): false
   when the race has none known. */
bool TrackRead();
int TrackSections();
/* The place on the road nearest PLACE; HINT (a section, or -1) is where to
   look first. `off` is how far from the road's surface it is, in metres (0
   on it). */
RoadPlace TrackLocate(Vec place, float hint, float* off = nullptr);
/* The world's place of a road place, the way along the road there (towards
   the next section), the way across (towards positive `across`), half the
   road's width and a section's length. */
Vec TrackWorld(RoadPlace place, Vec* along = nullptr, Vec* across = nullptr, float* half_width = nullptr,
               float* section_length = nullptr);
/* `along` brought into the road's range (it is a loop). */
float TrackWrap(float along);
/* The way from A to B along the road, in sections: the shorter way round. */
float TrackAhead(float a, float b);

// ------------------------------------------------------------ the drawing (mk_draw.cpp)

/* (kModels: those of the models' file; the burst is the drawing's own) */
enum Model { kModelGreen, kModelRed, kModelBlue, kModelBox, kModelBanana, kModels, kModelBurst = kModels, kShapes };

/* Something to draw: a model at a place of the world, tilted about its
   right by `tilt` then turned about the upright by `turn` (radians), `size`
   times its own size, its colours `fade` of their own. */
struct Thing {
    int model = kModelGreen;
    Vec place;
    float turn = 0, tilt = 0;
    float size = 1, fade = 1;
};

/* The things drawn in the race's 3D, lit as its cars are. Called as the
   view's fog begins (0x002419C0); `clock` in seconds, for what moves on a
   thing. */
void Draw(lifted::Context& c, const std::vector<Thing>& things, float clock);
/* The next `count` cars' lighting said (B3_MK_TEST's "lights"). */
void LogLights(int count);
/* Where the race's camera, as it last drew, has a place of the world: how
   far, and how much to its right (-1 full left, 1 full right; a place behind
   it too). False before any picture. */
bool Hear(Vec place, float* distance, float* pan);

// ------------------------------------------------------------ the sounds (mk_sound.cpp)

/* A shell in flight, as this PC's player hears it: how far, how much to the
   right, how fast it closes in (metres a second; going away, less than 0). */
struct Sound {
    u32 id = 0;
    float distance = 0, pan = 0, closing = 0;
};
/* The shells heard this frame (those no more named fade out). */
void Sounds(const std::vector<Sound>& shells);
/* A hit, heard from there. */
void SoundHit(float distance, float pan);

}  // namespace mk
