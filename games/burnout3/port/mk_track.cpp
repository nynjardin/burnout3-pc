/*
 * MK ULTRA: the race's road, from the game's own description of it.
 *
 * The game keeps the track as a row of cross-sections, about 6 m apart all
 * the way round (Silver Lake: 1013 of them, 6.4 km), cut across into lanes:
 * 0x0064D344 points at its header -
 *
 *   +0x04  lanes, how many          +0x14  the lanes (16 bytes each)
 *   +0x08  sections, how many       +0x18  each section's distance from the
 *   +0x20  the points (16 bytes            first, in metres (8 bytes each)
 *          each: x, y, z)
 *
 * - a lane being three pointers and a count: the first to two point numbers
 * a section (16 bits each), the lane's two edges there. The lanes that run
 * the whole way round (their count the sections') lie side by side, an edge
 * shared with the next: the first and the last of them are 50 m of ground
 * beside the road, those between them the road itself. So the road's two
 * edges at a section are the first road lane's first point and the last
 * one's second. The other lanes are side roads and are left alone.
 *
 * A car's place along it is the game's too: car +0x1348 (metres from the
 * start, laps added), and its rank in the race car +0x10C0 (mk_ultra.cpp).
 */

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "mk_ultra.h"

namespace mk {
namespace {

constexpr u32 kTrack = 0x0064D344u;

struct Section {
    Vec left, right;
};
std::vector<Section> g_sections;
u32 g_header = 0, g_points = 0, g_first_point = 0;

Vec Middle(int i) { return (g_sections[i].left + g_sections[i].right) * 0.5f; }
int Wrapped(int i) {
    const int n = int(g_sections.size());
    return ((i % n) + n) % n;
}

}  // namespace

bool TrackRead() {
    const u32 header = generated::ReadU32(kTrack);
    if (!InRam(header)) {
        g_sections.clear();
        g_header = 0;
        return false;
    }
    const u32 lanes = generated::ReadU32(header + 0x04u), sections = generated::ReadU32(header + 0x08u);
    const u32 lane_table = generated::ReadU32(header + 0x14u), points = generated::ReadU32(header + 0x20u);
    // As read before: kept.
    if (header == g_header && points == g_points && !g_sections.empty() && sections == g_sections.size() &&
        InRam(points) && generated::ReadU32(points) == g_first_point)
        return true;
    g_sections.clear();
    g_header = 0;
    if (lanes == 0 || lanes > 64 || sections < 16 || sections > 20000 || !InRam(lane_table) || !InRam(points)) return false;
    // The lanes that go all the way round.
    std::vector<u32> whole;
    for (u32 i = 0; i < lanes; ++i) {
        const u32 lane = lane_table + 16u * i;
        if ((generated::ReadU32(lane + 12u) & 0xFFFFu) == sections && InRam(generated::ReadU32(lane) & ~3u))
            whole.push_back(generated::ReadU32(lane));
    }
    if (whole.empty()) return false;
    // The road: those between the first and the last (the ground beside it).
    const u32 first = whole.size() >= 3 ? whole[1] : whole.front();
    const u32 last = whole.size() >= 3 ? whole[whole.size() - 2] : whole.back();
    g_sections.resize(sections);
    for (u32 i = 0; i < sections; ++i) {
        const u32 a = generated::ReadU16(first + 4u * i), b = generated::ReadU16(last + 4u * i + 2u);
        g_sections[i].left = Vec3(points + 16u * a);
        g_sections[i].right = Vec3(points + 16u * b);
    }
    g_header = header;
    g_points = points;
    g_first_point = generated::ReadU32(points);
    if (std::getenv("B3_MK_LOG")) {
        float width = 0;
        for (const Section& s : g_sections) width += Length(s.right - s.left);
        std::fprintf(stderr, "[mk] the road: %u sections, %zu lanes all the way round, %.1f m wide on average\n",
                     unsigned(sections), whole.size(), width / float(sections));
    }
    return true;
}

int TrackSections() { return int(g_sections.size()); }

float TrackWrap(float along) {
    const float n = float(g_sections.size());
    if (n <= 0) return 0;
    along = std::fmod(along, n);
    return along < 0 ? along + n : along;
}

float TrackAhead(float a, float b) {
    const float n = float(g_sections.size());
    if (n <= 0) return 0;
    float d = std::fmod(b - a, n);
    if (d > n * 0.5f) d -= n;
    if (d < -n * 0.5f) d += n;
    return d;
}

Vec TrackWorld(RoadPlace place, Vec* along, Vec* across, float* half_width, float* section_length) {
    if (g_sections.empty()) return {};
    const float s = TrackWrap(place.along);
    const int i = Wrapped(int(s)), j = Wrapped(i + 1);
    const float t = s - float(int(s));
    const Vec left = g_sections[i].left + (g_sections[j].left - g_sections[i].left) * t;
    const Vec right = g_sections[i].right + (g_sections[j].right - g_sections[i].right) * t;
    const Vec middle = (left + right) * 0.5f;
    const float width = std::max(0.5f, Length(right - left));
    const Vec way = Middle(j) - Middle(i);
    if (along) *along = Unit(way);
    if (across) *across = Unit(Flat(right - left));
    if (half_width) *half_width = width * 0.5f;
    if (section_length) *section_length = std::max(0.5f, Length(way));
    // Across the road, its slope from edge to edge.
    Vec out = middle + Unit(Flat(right - left)) * place.across;
    out.y = middle.y + (right.y - left.y) * std::clamp(place.across / width, -0.5f, 0.5f);
    return out;
}

RoadPlace TrackLocate(Vec place, float hint, float* off) {
    RoadPlace out;
    const int n = int(g_sections.size());
    if (n == 0) return out;
    int best = -1;
    float best_distance = 1e30f;
    const auto look = [&](int from, int to) {
        for (int k = from; k <= to; ++k) {
            const int i = Wrapped(k);
            const Vec d = Middle(i) - place;
            // (a bridge over the road is another height)
            const float distance = d.x * d.x + d.z * d.z + 4.0f * d.y * d.y;
            if (distance < best_distance) {
                best_distance = distance;
                best = i;
            }
        }
    };
    if (hint >= 0) look(int(hint) - 30, int(hint) + 30);
    if (best < 0 || best_distance > 40.0f * 40.0f) look(0, n - 1);
    // Between this section and the one before or after: where along.
    float along = float(best);
    for (int side = -1; side <= 0; ++side) {
        const int i = Wrapped(best + side), j = Wrapped(i + 1);
        const Vec way = Middle(j) - Middle(i);
        const float length2 = Dot(Flat(way), Flat(way));
        if (length2 < 1e-4f) continue;
        const float t = Dot(Flat(place - Middle(i)), Flat(way)) / length2;
        if (t >= 0.0f && t <= 1.0f) {
            along = float(i) + t;
            break;
        }
    }
    out.along = TrackWrap(along);
    Vec across;
    float half = 0;
    const Vec on = TrackWorld({out.along, 0}, nullptr, &across, &half);
    out.across = Dot(place - on, across);
    if (off) *off = std::max(0.0f, std::fabs(out.across) - half) + std::fabs(place.y - on.y) * 0.25f;
    return out;
}

}  // namespace mk
