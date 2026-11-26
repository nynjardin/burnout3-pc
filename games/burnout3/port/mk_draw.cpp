/*
 * MK ULTRA: its shots and item boxes drawn over the race's picture.
 *
 * Drawn after the race's HUD (0x001A0790), as GS registers in a 2D batch of
 * the game's own (widescreen.cpp knows its builders): the game's 2D is
 * packets appended in scratchpad from [gp-0x6D20], the next free place
 * [gp-0x5D98] (0 with no batch open); a block of registers (address + data:
 * [gp-0x5D90] is 0xA while one is open, its tag at [gp-0x5D94], the tag's
 * own words at 0x0067CEB0) takes one register an entry, 0x1FF entries
 * before 0x0021A4F0 sends the batch. 0x00219CA0 begins a batch (the 2D's
 * registers set), 0x00219D50 ends it. Places are the picture's 640 x 448,
 * from (1728, 1824) in the GS's own.
 *
 * Each thing is flat triangles, placed by the race's camera (graphics.cpp's
 * ProjectToPicture) and given the depth the 3D has there, the GS's depth
 * test on (TEST_1: greater or equal passes): a wall nearer than a shot hides
 * it. The depth buffer is only read (the 2D's own never writes it), so a
 * thing's triangles are sorted, farthest first.
 *
 * The models: "mk_ultra_assets.bin" beside the settings file (or
 * B3_MK_ASSETS), made on the player's PC from a disc image of their own by
 * the project's tools/mk_assets/make.py - never part of the port. Without
 * it each thing is a plain ball of its colour.
 */

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "mk_ultra.h"
#include "ps2host/settings.h"

// graphics.cpp: a place of the world on the race's picture (x, y: fractions
// of it), how far ahead of the camera, the picture's height a metre takes
// there and the depth buffer's value for it.
bool ProjectToPicture(const float* world, float* x, float* y, float* depth, float* per_metre, u32* z);

namespace mk {
namespace {

constexpr u32 kBatchStart = 0xFFFF92E0u, kBatchNow = 0xFFFFA268u, kBatchTag = 0xFFFFA26Cu, kBatchMode = 0xFFFFA270u;
constexpr u32 kBatchFlush = 0x0021A4F0u, kBatchBegin = 0x00219CA0u, kBatchEnd = 0x00219D50u, kRegistersTag = 0x0067CEB0u;
constexpr u64 kGsPrim = 0x00, kGsRgbaq = 0x01, kGsXyz2 = 0x05, kGsAlpha1 = 0x42, kGsTest1 = 0x47;
constexpr u64 kTestDepth = 0x00050000, kTestAlways = 0x00030000;    // (the depth test on: >= passes; always)
constexpr int kMaxEntries = 14000;      // a frame's, all things together

struct Batch {
    lifted::Context& c;
    u32 gp;
    int entries = 0;
    /* Room for ENTRIES registers, and a block of registers open. */
    void Open(int entries_wanted) {
        const u32 now = generated::ReadU32(gp + kBatchNow) + 8u;
        const s32 used = s32((now - generated::ReadU32(gp + kBatchStart)) >> 4);
        if (0x1FF - used < entries_wanted + 2) {
            const lifted::Context saved = c;
            lifted::Call(c, kBatchFlush, 0x001A0790u);
            c = saved;
        }
        if (generated::ReadU32(gp + kBatchMode) == 0xAu) return;
        u32 at = generated::ReadU32(gp + kBatchNow);
        if (at & 0xFu) at += 8u;
        generated::Write32(gp + kBatchMode, 0xAu);
        generated::Write64(at, generated::ReadU64(kRegistersTag));
        generated::Write64(at + 8u, generated::ReadU64(kRegistersTag + 8u));
        generated::Write32(gp + kBatchTag, at);
        generated::Write32(gp + kBatchNow, at + 0x10u);
    }
    void Push(u64 data, u64 reg) {
        const u32 at = generated::ReadU32(gp + kBatchNow);
        generated::Write64(at, data);
        generated::Write64(at + 8u, reg);
        generated::Write32(gp + kBatchNow, at + 0x10u);
        const u32 tag = generated::ReadU32(gp + kBatchTag);
        generated::Write32(tag, generated::ReadU32(tag) + 1u);
        ++entries;
    }
};

u64 Xyz(float px, float py, u32 z) {
    const s32 gx = s32(std::lround((std::clamp(px, -1200.0f, 1800.0f) + 1728.0f) * 16.0f));
    const s32 gy = s32(std::lround((std::clamp(py, -1200.0f, 1600.0f) + 1824.0f) * 16.0f));
    return u64(u32(gx) & 0xFFFFu) | (u64(u32(gy) & 0xFFFFu) << 16) | (u64(z) << 32);
}

// ------------------------------------------------------------ the models

struct Triangle {
    Vec corner[3], normal;
    u8 rgba[4];
};
std::vector<Triangle> g_models[kModels];
bool g_models_read = false;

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
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return;
    char magic[4];
    u32 count = 0;
    static const char* const kNames[kModels] = {"green", "red", "blue", "box"};
    if (std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "MKU1", 4) == 0 && std::fread(&count, 4, 1, f) == 1) {
        for (u32 m = 0; m < count && m < 16; ++m) {
            char name[17] = {};
            u32 triangles = 0;
            if (std::fread(name, 1, 16, f) != 16 || std::fread(&triangles, 4, 1, f) != 1 || triangles > 20000) break;
            std::vector<Triangle> read(triangles);
            bool whole = true;
            for (Triangle& t : read) {
                float v[12];
                if (std::fread(v, 4, 12, f) != 12 || std::fread(t.rgba, 1, 4, f) != 4) {
                    whole = false;
                    break;
                }
                for (int i = 0; i < 3; ++i) t.corner[i] = {v[3 * i], v[3 * i + 1], v[3 * i + 2]};
                t.normal = {v[9], v[10], v[11]};
            }
            if (!whole) break;
            for (int k = 0; k < kModels; ++k)
                if (std::strcmp(name, kNames[k]) == 0) g_models[k] = std::move(read);
        }
    }
    std::fclose(f);
    std::fprintf(stderr, "[mk] models from %s: %zu, %zu, %zu and %zu triangles\n", path.c_str(), g_models[0].size(),
                 g_models[1].size(), g_models[2].size(), g_models[3].size());
}

constexpr u32 kPlain[kModels] = {0x3CC828u, 0x2828DCu, 0xFF6E3Cu, 0x30D0F0u};     // (0xBBGGRR)

/* A plain ball at PLACE (no models): three discs, the depth test as set. */
void Ball(Batch& batch, Vec place, u32 colour, float radius) {
    const float world[3] = {place.x, place.y + radius, place.z};
    float x = 0, y = 0, depth = 0, per_metre = 0;
    u32 z = 0;
    if (!ProjectToPicture(world, &x, &y, &depth, &per_metre, &z)) return;
    if (x < -0.2f || x > 1.2f || y < -0.2f || y > 1.2f) return;
    const float ry = std::clamp(radius * per_metre * 448.0f, 2.0f, 120.0f);
    // The 2D's 640 is the picture's whole width, whatever its shape: a 4:3 disc there.
    const float rx = ry * (640.0f / 448.0f) / ps2host::PictureAspect();
    const float px = x * 640.0f, py = y * 448.0f;
    const auto disc = [&](float cx, float cy, float dx, float dy, u32 rgb, u32 alpha) {
        constexpr int kSides = 16;
        batch.Open(kSides + 4);
        batch.Push(0x45, kGsPrim);                   // a fan, blended, no texture
        batch.Push(u64(rgb & 0xFFFFFFu) | (u64(alpha) << 24) | (u64(0x3F800000u) << 32), kGsRgbaq);
        batch.Push(Xyz(cx, cy, z), kGsXyz2);
        for (int i = 0; i <= kSides; ++i) {
            const float a = 6.2831853f * float(i) / float(kSides);
            batch.Push(Xyz(cx + dx * std::cos(a), cy + dy * std::sin(a), z), kGsXyz2);
        }
    };
    disc(px, py, rx * 1.25f, ry * 1.25f, 0x101010u, 0x70);
    disc(px, py, rx, ry, colour, 0x80);
    disc(px - rx * 0.3f, py - ry * 0.35f, rx * 0.3f, ry * 0.3f, 0xFFFFFFu, 0x50);
}

/* A model at PLACE, turned by TURN. */
void Solid(Batch& batch, const std::vector<Triangle>& model, Vec place, float turn) {
    struct Flat {
        float depth;
        u64 colour, xyz[3];
    };
    static std::vector<Flat> flats;
    flats.clear();
    const float cs = std::cos(turn), sn = std::sin(turn);
    const Vec light = Unit({0.35f, 0.8f, 0.45f});
    for (const Triangle& t : model) {
        Flat flat;
        flat.depth = 0;
        bool seen = true;
        for (int i = 0; i < 3 && seen; ++i) {
            const Vec& p = t.corner[i];
            const float world[3] = {place.x + p.x * cs + p.z * sn, place.y + p.y, place.z - p.x * sn + p.z * cs};
            float x = 0, y = 0, depth = 0, per_metre = 0;
            u32 z = 0;
            seen = ProjectToPicture(world, &x, &y, &depth, &per_metre, &z);
            flat.xyz[i] = Xyz(x * 640.0f, y * 448.0f, z);
            flat.depth += depth;
        }
        if (!seen) continue;
        const Vec n = {t.normal.x * cs + t.normal.z * sn, t.normal.y, -t.normal.x * sn + t.normal.z * cs};
        const float shade = 0.6f + 0.4f * std::max(0.0f, Dot(n, light));
        const auto lit = [&](u8 v) { return u64(std::min(255.0f, float(v) * shade)); };
        flat.colour = lit(t.rgba[0]) | (lit(t.rgba[1]) << 8) | (lit(t.rgba[2]) << 16) |
                      (u64((u32(t.rgba[3]) * 0x80u + 127u) / 255u) << 24) | (u64(0x3F800000u) << 32);
        flats.push_back(flat);
    }
    std::sort(flats.begin(), flats.end(), [](const Flat& a, const Flat& b) { return a.depth > b.depth; });
    bool begun = false;
    for (const Flat& flat : flats) {
        if (batch.entries > kMaxEntries) break;
        const u32 before = generated::ReadU32(batch.gp + kBatchNow);
        batch.Open(6);
        // (a batch sent on the way starts the triangles again)
        if (!begun || generated::ReadU32(batch.gp + kBatchNow) < before) batch.Push(0x43, kGsPrim);     // triangles, flat, blended
        begun = true;
        batch.Push(flat.colour, kGsRgbaq);
        for (int i = 0; i < 3; ++i) batch.Push(flat.xyz[i], kGsXyz2);
    }
}

}  // namespace

void Draw(lifted::Context& c, std::vector<Thing> things) {
    if (things.empty()) return;
    if (!g_models_read) ReadModels();
    Batch batch{c, u32(c.r[28])};
    // No batch open after the HUD: one of the mod's own.
    if (generated::ReadU32(batch.gp + kBatchStart) == 0 || generated::ReadU32(batch.gp + kBatchNow) != 0) return;
    // Farthest first, and only what the camera sees, near enough to matter.
    struct Seen {
        float depth;
        const Thing* thing;
    };
    std::vector<Seen> seen;
    for (const Thing& t : things) {
        const float world[3] = {t.place.x, t.place.y, t.place.z};
        float x = 0, y = 0, depth = 0, per_metre = 0;
        u32 z = 0;
        if (!ProjectToPicture(world, &x, &y, &depth, &per_metre, &z)) continue;
        if (depth > 400.0f || x < -0.3f || x > 1.3f || y < -0.3f || y > 1.3f) continue;
        seen.push_back({depth, &t});
    }
    if (seen.empty()) return;
    std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.depth > b.depth; });
    const lifted::Context saved = c;
    lifted::Call(c, kBatchBegin, 0x001A0790u);
    c = saved;
    batch.Open(4);
    batch.Push(0x44, kGsAlpha1);                 // (the source over what is there, by its alpha)
    batch.Push(kTestDepth, kGsTest1);
    static const bool plain = std::getenv("B3_MK_PLAIN") != nullptr;
    for (const Seen& s : seen) {
        const Thing& t = *s.thing;
        const std::vector<Triangle>& model = g_models[t.model];
        // Far away a model is a few pixels: its ball.
        if (model.empty() || plain || s.depth > 220.0f || batch.entries > kMaxEntries - 1500)
            Ball(batch, t.place, kPlain[t.model], t.model == kModelBox ? 0.8f : 0.6f);
        else
            Solid(batch, model, t.place, t.turn);
    }
    batch.Open(2);
    batch.Push(kTestAlways, kGsTest1);
    lifted::Call(c, kBatchEnd, 0x001A0790u);
    c = saved;
}

}  // namespace mk
