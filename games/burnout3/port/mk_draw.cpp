/*
 * MK ULTRA: its shots and item boxes drawn in the race's 3D.
 *
 * Drawn as the view's fog begins (graphics.cpp's Fog, 0x002419C0: the
 * world and the cars are drawn, the view's effects and its particles not
 * yet), as GS registers written into the game's own packets the way the
 * port's effects are (graphics.cpp's EmitEffect: room taken with
 * 0x001F3080(0x80000000, quadwords), the packets' cursor at gp-0x5EB0; a
 * packet goes out whenever the scratchpad fills, so each is whole in
 * itself). So a shot is part of the picture the camera's matrix was made
 * for, behind what is nearer (the GS's depth test, its depth written: the
 * fog, the blur and the glow take it as they take a car).
 *
 * Each thing is textured triangles: its corners placed by the race's camera
 * (graphics.cpp's RaceView: RenderWare's view matrix, the depth zScale / w +
 * zShift), cut at the camera's near plane, lit as the game lights its cars.
 *
 * The light: the cars' VU1 program takes a quadratic form of the normal
 * (data memory 966-969, in the car's own axes - 962-965 its matrix; the
 * colour 128 e) made by the game for where each car is: vu_native_rw.cpp
 * hands every car's over (MkLightProbe) and a thing takes the nearest car's -
 * dark where the cars are dark. With none known, a light from above.
 *
 * The textures: the game leaves no room in GS memory for any (a race fills
 * its 4 MB: its buffers, the textures it sends every frame from 0x3560 on,
 * fixed ones before - 0x3460 is its far scenery's - and more in the depth
 * buffer's unused byte). So they are the port's own (the engine's
 * texture_pack::SetHostTexture): a draw whose TEX0 names one of kTexturePlace's
 * samples its picture, GS memory not read. Only the GPU renderer does that:
 * under the software GS the things are plain ones.
 *
 * The models and the picture: "mk_ultra_assets.bin" beside the settings
 * file (or B3_MK_ASSETS), made on the player's PC from a disc image of their
 * own by the project's tools/mk_assets/make.py - never part of the port.
 * Without it each shot is a plain ball of its colour, a box a plain box.
 * Not drawn in a split screen.
 */

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#include "mk_ultra.h"
#include "ps2host/settings.h"
#include "ps2host/texture_pack.h"

void F_001F3080(lifted::Context& c);        // room in the game's packets

// graphics.cpp: the race's view as its fog begins - RenderWare's view matrix
// (out[j] = x m[j] + y m[3 + j] + z m[6 + j] + m[9 + j]: the picture's 0-1
// across and down once divided by out[2], the depth ahead), the depth
// buffer's mapping, where the camera is, and the view's FRAME and ZBUF.
// False with no camera, or in a split screen.
bool RaceView(float* m, float* z_scale, float* z_shift, float* eye, u64* frame, u64* zbuf);

namespace {

// ------------------------------------------------------------ the light

/* A car's lighting as its VU1 program was given it. */
struct Probe {
    mk::Vec right, up, at, place;
    float m[4][4];
};
constexpr int kProbes = 96;
std::mutex g_probe_lock;
Probe g_probes[kProbes];
int g_probe_count = 0, g_probe_next = 0;
float g_probe_last[32];                      // (962-969 of the last one kept)
std::atomic<bool> g_probes_wanted{false};
std::atomic<int> g_probe_log{0};

}  // namespace

/* vu_native_rw.cpp: VU1's data memory as the cars' program starts on a new
   object (its transform to be rebuilt). On VU1's thread. */
void MkLightProbe(const float* d) {
    if (!g_probes_wanted.load(std::memory_order_relaxed)) return;
    const float* block = d + 4 * 962;
    std::lock_guard<std::mutex> hold(g_probe_lock);
    if (std::memcmp(block, g_probe_last, sizeof g_probe_last) == 0) return;
    std::memcpy(g_probe_last, block, sizeof g_probe_last);
    Probe& p = g_probes[g_probe_next];
    g_probe_next = (g_probe_next + 1) % kProbes;
    g_probe_count = std::min(g_probe_count + 1, kProbes);
    p.right = {block[0], block[1], block[2]};
    p.up = {block[4], block[5], block[6]};
    p.at = {block[8], block[9], block[10]};
    p.place = {block[12], block[13], block[14]};
    std::memcpy(p.m, block + 16, sizeof p.m);
    if (g_probe_log.load() > 0) {
        --g_probe_log;
        std::fprintf(stderr, "[mk] light at (%.1f %.1f %.1f): up %.2f, down %.2f, sides %.2f %.2f %.2f %.2f\n", p.place.x,
                     p.place.y, p.place.z, p.m[3][3] + 2 * p.m[1][3] + p.m[1][1], p.m[3][3] - 2 * p.m[1][3] + p.m[1][1],
                     p.m[3][3] + 2 * p.m[0][3] + p.m[0][0], p.m[3][3] - 2 * p.m[0][3] + p.m[0][0],
                     p.m[3][3] + 2 * p.m[2][3] + p.m[2][2], p.m[3][3] - 2 * p.m[2][3] + p.m[2][2]);
    }
}

namespace mk {

void LogLights(int count) { g_probe_log = count; }

namespace {

constexpr u32 kPacketCursor = 0xFFFFA150u;      // gp-0x5EB0
constexpr u64 kGsPrim = 0x00, kGsRgbaq = 0x01, kGsSt = 0x02, kGsXyz2 = 0x05, kGsTex0 = 0x06, kGsClamp = 0x08,
              kGsTex1 = 0x14, kGsXyOffset = 0x18, kGsAlpha = 0x42, kGsTest = 0x47, kGsFrame = 0x4C, kGsZbuf = 0x4E;
// The file's picture; the TBP0 the parts' textures are named by (a part's two
// blocks on from the one before: no texels are there, see above - and never a
// page's first block: a texture there may be taken for a buffer the GPU drew,
// and read from it); and what the
// registers hold as the fog begins (a race's trace): put back after.
constexpr u32 kAtlasW = 256, kAtlasH = 128;
constexpr u32 kTexturePlace = 0x3461u;
constexpr u64 kTestBefore = 0x5000Bu, kAlphaBefore = 0x8000000044ull;
constexpr u64 kTestSolid = 0x5040Bu;         // alpha >= 0x40 passes, depth >= passes
constexpr u64 kTestBlended = 0x50000u;       // depth >= passes
constexpr u64 kAlphaOver = 0x44u;            // the source over what is there, by its alpha
constexpr u64 kAlphaAdded = 0x8000000068ull; // the source added
constexpr int kMaxTriangles = 5000;          // a picture's, all things together
constexpr u32 kChunk = 120;                  // quadwords a packet, its tag apart

/* GS registers into the game's packets, a packet whenever enough wait. */
struct Packets {
    lifted::Context& c;
    u32 gp;
    bool failed = false;
    std::vector<u64> waiting;                  // (data, register) pairs

    /* Room for `quadwords` at the packets' cursor: its address, 0 if there is none. */
    u32 Room(u32 quadwords) {
        const lifted::Context saved = c;
        c.r[4] = 0x80000000u;
        c.r[5] = quadwords;
        F_001F3080(c);
        const u32 cursor = generated::ReadU32(gp + kPacketCursor);
        const s64 budget = c.budget;
        const u32 attention = c.attention;
        c = saved;
        c.budget = budget;
        c.attention = attention;
        if (!cursor) failed = true;
        return cursor;
    }
    void Send() {
        const u32 count = u32(waiting.size() / 2);
        if (!count || failed) {
            waiting.clear();
            return;
        }
        const u32 at = Room(count + 1);
        if (at) {
            generated::Write64(at, u64(count) | (1u << 15) | (1ull << 60));     // NLOOP, EOP, one register: A+D
            generated::Write64(at + 8, 0xE);
            for (u32 i = 0; i < count; ++i) {
                generated::Write64(at + 16 * (1 + i), waiting[2 * i]);
                generated::Write64(at + 16 * (1 + i) + 8, waiting[2 * i + 1]);
            }
            generated::Write32(gp + kPacketCursor, at + 16 * (count + 1));
        }
        waiting.clear();
    }
    void Reg(u64 data, u64 reg) {
        waiting.push_back(data);
        waiting.push_back(reg);
    }
    /* Room for `registers` more in the packet that waits. */
    void Before(u32 registers) {
        if (waiting.size() / 2 + registers > kChunk) Send();
    }
};

// ------------------------------------------------------------ the models

enum Mode : u32 { kSolid, kBlended, kAdded };
constexpr u32 kFacing = 1, kScrolls = 2;

struct Corner {
    Vec place, normal;
    float u = 0, v = 0;             // across and down its texture, 0-1 (read: in the file's picture's pixels)
};
struct Part {
    u32 mode = kSolid, flags = 0;
    bool textured = false;
    u16 region[4] = {};             // of the file's picture: min u, max u, min v, max v
    u64 tex0 = 0, clamp = 0;        // its texture's registers
    u8 rgba[4] = {255, 255, 255, 255};
    float light = 1.0f;             // how much of the place's light it takes (the rest its own)
    std::vector<Corner> corners;    // three a triangle
};
struct Shape {
    std::vector<Part> parts;
};
Shape g_models[kShapes];
bool g_models_read = false;
int g_textures = 0;                 // host textures made

int Log2(u32 v) {
    int n = 0;
    while ((1u << n) < v) ++n;
    return n;
}

/* A part's texture: its region of the file's picture as a host texture, and
   the TEX0 and CLAMP that draw it. A corner's u and v become the region's own. */
void MakeTexture(Part& part, const std::vector<u8>& pixels) {
    const u32 x0 = part.region[0], y0 = part.region[2], w = part.region[1] - x0 + 1u, h = part.region[3] - y0 + 1u;
    std::vector<u32> rgba(w * h);
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) {
            const u8* p = &pixels[4 * ((y0 + y) * kAtlasW + x0 + x)];
            // (alpha as the GS's: 0x80 solid)
            rgba[y * w + x] = u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32((u32(p[3]) * 0x80u + 127u) / 255u) << 24);
        }
    // PSMCT32, its alpha used, MODULATE; held at its edges - a scrolling one's rows repeated.
    part.tex0 = u64(kTexturePlace + 2u * u32(g_textures++)) | (u64(std::max(1u, w / 64)) << 14) | (u64(Log2(w)) << 26) |
                (u64(Log2(h)) << 30) | (1ull << 34);
    part.clamp = (part.flags & 2u) ? 1u : 1u | (1u << 2);
    ps2host::texture_pack::SetHostTexture(part.tex0, ps2host::texture_pack::MakeImage(std::move(rgba), w, h));
    for (Corner& k : part.corners) {
        k.u = (k.u - float(x0)) / float(w);
        k.v = (k.v - float(y0)) / float(h);
    }
}

/* A plain ball of a colour, cream below: a shot without the models. */
Shape PlainBall(u32 rgb, float radius, float lift) {
    Shape shape;
    Part part;
    constexpr int kAround = 12, kDown = 7;
    const auto corner = [&](int i, int j) {
        const float a = 6.2831853f * float(i) / float(kAround), b = 3.1415927f * float(j) / float(kDown);
        Corner k;
        k.normal = {std::sin(b) * std::cos(a), std::cos(b), std::sin(b) * std::sin(a)};
        k.place = k.normal * radius + Vec{0, lift, 0};
        return k;
    };
    Part below = part;
    part.rgba[0] = u8(rgb), part.rgba[1] = u8(rgb >> 8), part.rgba[2] = u8(rgb >> 16);
    below.rgba[0] = 236, below.rgba[1] = 214, below.rgba[2] = 150;
    for (int j = 0; j < kDown; ++j)
        for (int i = 0; i < kAround; ++i) {
            const Corner a = corner(i, j), b = corner(i + 1, j), d = corner(i, j + 1), e = corner(i + 1, j + 1);
            std::vector<Corner>& into = (j >= kDown - 3 ? below : part).corners;
            if (j > 0) into.insert(into.end(), {a, b, d});
            if (j < kDown - 1) into.insert(into.end(), {b, e, d});
        }
    shape.parts.push_back(std::move(part));
    shape.parts.push_back(std::move(below));
    return shape;
}

/* A plain see-through box. */
Shape PlainBox(float half) {
    Shape shape;
    Part part;
    part.mode = kBlended;
    part.light = 0.5f;
    part.rgba[0] = 240, part.rgba[1] = 200, part.rgba[2] = 60, part.rgba[3] = 150;
    static const int kFaces[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const auto& f : kFaces) {
        const Vec n = {float(f[0]), float(f[1]), float(f[2])};
        const Vec a = {float(f[1]), float(f[2]), float(f[0])}, b = {float(f[2]), float(f[0]), float(f[1])};
        const auto corner = [&](float s, float t) {
            Corner k;
            k.normal = n;
            k.place = (n + a * s + b * t) * half;
            return k;
        };
        part.corners.insert(part.corners.end(), {corner(-1, -1), corner(1, -1), corner(1, 1), corner(-1, -1), corner(1, 1),
                                                 corner(-1, 1)});
    }
    shape.parts.push_back(std::move(part));
    return shape;
}

constexpr u32 kPlain[3] = {0x28C83Cu, 0x2828DCu, 0xF06E28u};     // (0xBBGGRR)

void ReadModels() {
    g_models_read = true;
    std::string path;
    if (const char* given = std::getenv("B3_MK_ASSETS")) {
        path = given;
    } else {
        path = ps2host::SettingsPath();
        const std::size_t slash = path.find_last_of("/\\");
        path = (slash == std::string::npos ? std::string() : path.substr(0, slash + 1)) + "mk_ultra_assets.bin";
    }
    static const char* const kNames[kModels] = {"green", "red", "blue", "box", "banana"};
    bool read = false;
    // (no host textures under the software GS)
    std::FILE* f = std::getenv("B3_MK_PLAIN") || !ps2host::GpuPrimary() ? nullptr : std::fopen(path.c_str(), "rb");
    if (f) {
        char magic[4];
        u32 size[2] = {}, count = 0;
        std::vector<u8> pixels(kAtlasW * kAtlasH * 4);
        Shape shapes[kModels];
        bool whole = std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "MKU2", 4) == 0 && std::fread(size, 4, 2, f) == 2 &&
                     size[0] == kAtlasW && size[1] == kAtlasH && std::fread(pixels.data(), 1, pixels.size(), f) == pixels.size() &&
                     std::fread(&count, 4, 1, f) == 1 && count <= 16;
        for (u32 m = 0; whole && m < count; ++m) {
            char name[17] = {};
            u32 parts = 0;
            whole = std::fread(name, 1, 16, f) == 16 && std::fread(&parts, 4, 1, f) == 1 && parts <= 16;
            Shape shape;
            for (u32 p = 0; whole && p < parts; ++p) {
                Part part;
                u32 triangles = 0;
                part.textured = true;
                whole = std::fread(&part.mode, 4, 1, f) == 1 && std::fread(&part.flags, 4, 1, f) == 1 &&
                        std::fread(part.region, 2, 4, f) == 4 && std::fread(part.rgba, 1, 4, f) == 4 &&
                        std::fread(&triangles, 4, 1, f) == 1 && triangles <= 4000 && part.mode <= kAdded &&
                        part.region[1] < kAtlasW && part.region[3] < kAtlasH && part.region[0] <= part.region[1] &&
                        part.region[2] <= part.region[3];
                part.corners.resize(whole ? triangles * 3 : 0);
                for (Corner& k : part.corners) {
                    float v[8];
                    if (std::fread(v, 4, 8, f) != 8) {
                        whole = false;
                        break;
                    }
                    k.place = {v[0], v[1], v[2]};
                    k.normal = {v[3], v[4], v[5]};
                    k.u = v[6];
                    k.v = v[7];
                }
                shape.parts.push_back(std::move(part));
            }
            for (int k = 0; whole && k < kModels; ++k)
                if (std::strcmp(name, kNames[k]) == 0) shapes[k] = std::move(shape);
        }
        std::fclose(f);
        // (a file made before the banana has none: a plain one then)
        for (int k = 0; k < kModels; ++k) whole = whole && (k == kModelBanana || !shapes[k].parts.empty());
        if (whole) {
            read = true;
            for (int k = 0; k < kModels; ++k) g_models[k] = std::move(shapes[k]);
            // The box keeps some light of its own; its glass's light is all its own.
            for (Part& p : g_models[kModelBox].parts) {
                p.light = p.mode == kAdded ? 0.0f : 0.6f;
                // (its glass's light a glint, not a glare; its faces seen through to its mark)
                if (p.mode == kAdded)
                    for (int ch = 0; ch < 3; ++ch) p.rgba[ch] = 96;
                if (p.mode == kBlended) p.rgba[3] = 96;
            }
            for (Shape& shape : g_models)
                for (Part& part : shape.parts) MakeTexture(part, pixels);
        }
    }
    if (!read) {
        for (int k = 0; k < 3; ++k) g_models[k] = PlainBall(kPlain[k], 0.6f, 0.6f);
        g_models[kModelBox] = PlainBox(0.8f);
    }
    if (g_models[kModelBanana].parts.empty()) g_models[kModelBanana] = PlainBall(0x28D2F0u, 0.4f, 0.4f);
    // A hit's burst: a ball of light, added to the picture.
    g_models[kModelBurst] = PlainBall(0x2896FFu, 1.0f, 0.0f);
    for (Part& p : g_models[kModelBurst].parts) {
        p.mode = kAdded;
        p.light = 0.0f;
        p.rgba[0] = 255, p.rgba[1] = 150, p.rgba[2] = 40;
    }
    std::fprintf(stderr, "[mk] models: %s\n", read ? path.c_str() : "plain ones (no mk_ultra_assets.bin)");
}

// ------------------------------------------------------------ a picture's triangles

struct Seen {
    float x, y, w;              // the picture's pixels (640 x 448), the depth ahead
    float u, v;
    u8 rgba[4];
};
struct Triangle {
    Seen corner[3];
    const Part* part;
    bool back;                  // faces away from the camera
};

struct View {
    float m[12], z_scale, z_shift;
    Vec eye;
};

/* A place of the world, as RenderWare's view matrix has it: the picture's
   0-1 across and down times the depth, and the depth. */
void ToView(const View& view, Vec p, float* out) {
    for (int j = 0; j < 3; ++j) out[j] = p.x * view.m[j] + p.y * view.m[3 + j] + p.z * view.m[6 + j] + view.m[9 + j];
}

/* The light a surface facing `normal` takes at `place`: 1 the full light of
   the game's cars' own. */
struct Light {
    bool known = false;
    Probe probe;
    float Of(Vec normal) const {
        if (!known) return 0.42f + 0.38f * std::max(0.0f, Dot(normal, Unit(Vec{0.35f, 0.8f, 0.45f})));
        const float n[3] = {Dot(probe.right, normal), Dot(probe.up, normal), Dot(probe.at, normal)};
        float e = probe.m[3][3];
        for (int i = 0; i < 3; ++i) {
            e += 2.0f * n[i] * probe.m[i][3];
            for (int j = 0; j < 3; ++j) e += n[i] * probe.m[i][j] * n[j];
        }
        return std::clamp(e, 0.0f, 2.0f);
    }
};
Light LightAt(Vec place) {
    Light light;
    std::lock_guard<std::mutex> hold(g_probe_lock);
    float best = 1e30f;
    for (int i = 0; i < g_probe_count; ++i) {
        const Vec d = g_probes[i].place - place;
        const float distance = Dot(d, d);
        if (distance < best) {
            best = distance;
            light.probe = g_probes[i];
            light.known = true;
        }
    }
    return light;
}

constexpr float kNear = 0.35f;              // metres ahead of the camera: nearer is cut away
// A car's paint is lit to 128 e and its texture drawn twice as bright as it
// is (the GS's MODULATE); a shell's own colours are bright ones: as much.
constexpr float kLightGain = 1.0f;

/* A thing's triangles, as the camera sees them, added to `out`. */
void Gather(const View& view, const Thing& thing, const Shape& shape, float clock, std::vector<Triangle>* out) {
    const Light light = LightAt(thing.place);
    const float cy = std::cos(thing.turn), sy = std::sin(thing.turn), cx = std::cos(thing.tilt), sx = std::sin(thing.tilt);
    // (the camera's way, level: a part turned to face it)
    const Vec to_eye = Unit(Flat(view.eye - thing.place));
    for (const Part& part : shape.parts) {
        const bool facing = (part.flags & kFacing) != 0;
        const auto turned = [&](Vec p) {
            if (facing) return Vec{p.x * to_eye.z + p.z * to_eye.x, p.y, -p.x * to_eye.x + p.z * to_eye.z};
            // tilted about its right, then turned about the upright
            const Vec t = {p.x, p.y * cx - p.z * sx, p.y * sx + p.z * cx};
            return Vec{t.x * cy + t.z * sy, t.y, -t.x * sy + t.z * cy};
        };
        const float scroll = (part.flags & kScrolls) ? std::fmod(clock * 0.55f, 16.0f) : 0.0f;
        for (std::size_t i = 0; i + 2 < part.corners.size(); i += 3) {
            if (int(out->size()) >= kMaxTriangles) return;
            float clip[3][3];
            Seen seen[3];
            Vec world[3], face = {};
            int behind = 0;
            for (int k = 0; k < 3; ++k) {
                const Corner& corner = part.corners[i + k];
                world[k] = thing.place + turned(corner.place) * thing.size;
                const Vec normal = turned(corner.normal);
                face = face + normal;
                ToView(view, world[k], clip[k]);
                if (clip[k][2] < kNear) ++behind;
                // its own light, or the place's
                const float lit = facing ? light.Of(to_eye) : light.Of(normal);
                const float shade = ((1.0f - part.light) * 0.9f + part.light * lit * kLightGain) * thing.fade;
                // (the GS's MODULATE: 0x80 is the texture's own colour; without one, 0xFF)
                const float full = part.textured ? 128.0f : 255.0f;
                for (int ch = 0; ch < 3; ++ch)
                    seen[k].rgba[ch] = u8(std::clamp(float(part.rgba[ch]) / 255.0f * shade * full, 0.0f, 255.0f));
                seen[k].rgba[3] = u8((u32(part.rgba[3]) * 0x80u + 127u) / 255u);
                seen[k].u = corner.u;
                seen[k].v = corner.v + scroll;
            }
            if (behind == 3) continue;
            const bool back = Dot(face, (world[0] + world[1] + world[2]) * (1.0f / 3.0f) - view.eye) > 0.0f;
            // Cut at the near plane: a polygon of up to four corners.
            struct Cut {
                float c[3], u, v, rgba[4];
            };
            Cut poly[4];
            int count = 0;
            for (int k = 0; k < 3; ++k) {
                const int n = (k + 1) % 3;
                const auto whole = [&](int which) {
                    Cut q;
                    std::memcpy(q.c, clip[which], sizeof q.c);
                    q.u = seen[which].u, q.v = seen[which].v;
                    for (int ch = 0; ch < 4; ++ch) q.rgba[ch] = float(seen[which].rgba[ch]);
                    return q;
                };
                const Cut a = whole(k), b = whole(n);
                const bool a_in = a.c[2] >= kNear, b_in = b.c[2] >= kNear;
                if (a_in) poly[count++] = a;
                if (a_in != b_in) {
                    const float t = (kNear - a.c[2]) / (b.c[2] - a.c[2]);
                    Cut q;
                    for (int j = 0; j < 3; ++j) q.c[j] = a.c[j] + (b.c[j] - a.c[j]) * t;
                    q.u = a.u + (b.u - a.u) * t, q.v = a.v + (b.v - a.v) * t;
                    for (int ch = 0; ch < 4; ++ch) q.rgba[ch] = a.rgba[ch] + (b.rgba[ch] - a.rgba[ch]) * t;
                    poly[count++] = q;
                }
            }
            if (count < 3) continue;
            Seen flat[4];
            bool inside = true, across = false;
            for (int k = 0; k < count; ++k) {
                flat[k].w = poly[k].c[2];
                flat[k].x = poly[k].c[0] / poly[k].c[2] * 640.0f;
                flat[k].y = poly[k].c[1] / poly[k].c[2] * 448.0f;
                flat[k].u = poly[k].u, flat[k].v = poly[k].v;
                for (int ch = 0; ch < 4; ++ch) flat[k].rgba[ch] = u8(poly[k].rgba[ch]);
                // (the GS's own range: what leaves it is not drawn)
                inside = inside && flat[k].x > -1600.0f && flat[k].x < 2200.0f && flat[k].y > -1700.0f && flat[k].y < 2100.0f;
                across = across || (flat[k].x > -8.0f && flat[k].x < 648.0f && flat[k].y > -8.0f && flat[k].y < 456.0f);
            }
            if (!inside) continue;
            // (off the picture altogether: all its corners to one side of it)
            bool off = false;
            if (!across) {
                const auto all = [&](auto test) {
                    for (int k = 0; k < count; ++k)
                        if (!test(flat[k])) return false;
                    return true;
                };
                off = all([](const Seen& s) { return s.x < 0.0f; }) || all([](const Seen& s) { return s.x > 640.0f; }) ||
                      all([](const Seen& s) { return s.y < 0.0f; }) || all([](const Seen& s) { return s.y > 448.0f; });
            }
            if (off) continue;
            for (int k = 1; k + 1 < count; ++k) out->push_back({{flat[0], flat[k], flat[k + 1]}, &part, back});
        }
    }
}

u64 Xyz(const View& view, const Seen& s) {
    const s32 gx = s32(std::lround((s.x + 1728.0f) * 16.0f)), gy = s32(std::lround((s.y + 1824.0f) * 16.0f));
    const float deep = view.z_scale / s.w + view.z_shift;
    const u32 z = deep <= 0.0f ? 0u : deep >= 16777215.0f ? 0xFFFFFFu : u32(deep);
    return u64(u32(std::clamp(gx, 0, 0xFFFF))) | (u64(u32(std::clamp(gy, 0, 0xFFFF))) << 16) | (u64(z) << 32);
}

u32 Bits(float f) {
    u32 b;
    std::memcpy(&b, &f, 4);
    return b;
}

/* The triangles of `mode` (and of that side, for the see-through ones). */
void Emit(Packets& out, const View& view, const std::vector<Triangle>& triangles, u32 mode, int side) {
    const Part* part = nullptr;
    for (const Triangle& t : triangles) {
        if (t.part->mode != mode || (side >= 0 && int(t.back) != side)) continue;
        out.Before(15);
        if (t.part != part) {
            // (a primitive begun again: a packet between two triangles is no matter)
            part = t.part;
            const u64 prim = 3u | (1u << 3) | (part->textured ? 1u << 4 : 0u) | (mode != kSolid ? 1u << 6 : 0u);
            if (part->textured) {
                out.Reg(part->tex0, kGsTex0);
                out.Reg(0x61, kGsTex1);         // bilinear
                out.Reg(part->clamp, kGsClamp);
            }
            out.Reg(prim, kGsPrim);
        }
        for (const Seen& s : t.corner) {
            const float q = 1.0f / s.w;
            if (t.part->textured)
                out.Reg(u64(Bits(s.u * q)) | (u64(Bits(s.v * q)) << 32), kGsSt);
            out.Reg(u64(s.rgba[0]) | (u64(s.rgba[1]) << 8) | (u64(s.rgba[2]) << 16) | (u64(s.rgba[3]) << 24) | (u64(Bits(q)) << 32),
                    kGsRgbaq);
            out.Reg(Xyz(view, s), kGsXyz2);
        }
    }
}

}  // namespace

namespace {
View g_heard;                   // the camera as it last drew (Hear)
bool g_heard_known = false;
}

bool Hear(Vec place, float* distance, float* pan) {
    if (!g_heard_known) return false;
    float out[3];
    ToView(g_heard, place, out);
    // (across the picture times the depth, from its middle; and the depth)
    const float across = out[0] - 0.5f * out[2], depth = out[2];
    const float length = std::sqrt(across * across + depth * depth);
    *pan = length > 1e-3f ? across / length : 0.0f;
    *distance = Length(place - g_heard.eye);
    return true;
}

void Draw(lifted::Context& c, const std::vector<Thing>& things, float clock) {
    g_probes_wanted = !things.empty();
    if (things.empty()) return;
    View view;
    float eye[3];
    u64 frame = 0, zbuf = 0;
    if (!RaceView(view.m, &view.z_scale, &view.z_shift, eye, &frame, &zbuf)) return;
    view.eye = {eye[0], eye[1], eye[2]};
    g_heard = view;
    g_heard_known = true;
    if (!g_models_read) ReadModels();
    // What the camera sees, the farthest first (the see-through ones over each other).
    struct Near {
        float depth;
        const Thing* thing;
    };
    std::vector<Near> near;
    for (const Thing& t : things) {
        float out[3];
        ToView(view, t.place + Vec{0, 0.6f, 0}, out);
        if (out[2] < -3.0f || out[2] > 450.0f) continue;
        if (out[2] > 3.0f) {
            const float x = out[0] / out[2], y = out[1] / out[2];
            if (x < -0.3f || x > 1.3f || y < -0.4f || y > 1.4f) continue;
        }
        near.push_back({out[2], &t});
    }
    if (near.empty()) return;
    std::sort(near.begin(), near.end(), [](const Near& a, const Near& b) { return a.depth > b.depth; });
    static std::vector<Triangle> triangles;
    triangles.clear();
    for (const Near& n : near) Gather(view, *n.thing, g_models[n.thing->model], clock, &triangles);
    if (triangles.empty()) return;

    Packets out{c, u32(c.r[28])};
    // The view's picture and depth: the picture's alpha kept (the fog's own), the depth written.
    out.Reg((frame & 0xFFFFFFFFull) | (0xFF000000ull << 32), kGsFrame);
    out.Reg(zbuf & ~(1ull << 32), kGsZbuf);
    out.Reg(u64(1728 * 16) | (u64(1824 * 16) << 32), kGsXyOffset);
    out.Reg(kTestSolid, kGsTest);
    Emit(out, view, triangles, kSolid, -1);
    // The see-through ones: no depth written; their far sides, then their near ones; then the light.
    out.Before(4);
    out.Reg(zbuf | (1ull << 32), kGsZbuf);
    out.Reg(kTestBlended, kGsTest);
    out.Reg(kAlphaOver, kGsAlpha);
    Emit(out, view, triangles, kBlended, 1);
    Emit(out, view, triangles, kBlended, 0);
    out.Before(2);
    out.Reg(kAlphaAdded, kGsAlpha);
    Emit(out, view, triangles, kAdded, 0);
    // As it was.
    out.Before(4);
    out.Reg(frame, kGsFrame);
    out.Reg(zbuf | (1ull << 32), kGsZbuf);
    out.Reg(kTestBefore, kGsTest);
    out.Reg(kAlphaBefore, kGsAlpha);
    out.Send();
    static bool told = false;
    if (out.failed && !told) {
        told = true;
        std::fprintf(stderr, "[mk] no room in the game's packets: some shots not drawn\n");
    }
}

}  // namespace mk
