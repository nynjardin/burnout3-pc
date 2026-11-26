/*
 * MK ULTRA (PC SETTINGS > MODS): shots between the race's cars, paid for in
 * boost. Three of them, chosen with CHANGE WEAPON and let go with FIRE
 * (controls.cpp: Select and R3 of the DualShock 2 the game reads, which the
 * race itself does not use):
 *
 *   GREEN  a quarter of the boost bar: straight ahead (behind while LOOK
 *          BACK is held), whoever is in its way
 *   RED    half the bar: after the car ahead
 *   BLUE   the whole bar: after the race's leader
 *
 * A shot is not an object of the game's: each PC of the race follows every
 * shot itself, from the message that fired it (its place, its heading, the
 * place of the car it is after), and each PC decides for the cars that are
 * its own - its player's, and the AI's cars for the PC that fired - that one
 * is hit, and crashes it with the game's own function, the one its network
 * code crashes a car with (0x001AF450). Nothing of the race's rules changes.
 *
 * The messages go beside the game's own, by the LAN lobby's discovery port
 * (lan_lobby.cpp, UDP 21801): the PC serving the lobby passes each one on to
 * the others. Out of a LAN game the shots are this PC's alone (the AI's cars
 * to aim at). The mod is a race setting: the serving player's for everyone
 * (lan_lobby.cpp, kRaceSettings).
 *
 * What the game's memory gives (NTSC-U; docs: the project's
 * idees/projectiles.md):
 *   0x0064D37C  the race's cars, how many; 0x0064D388 their objects
 *   car +0x00   RenderWare's matrix: right, up, at (16 bytes each), +0x30 place
 *   car +0x11C0 the boost bar's size, +0x11C4 the boost in it
 *   car +0x19AC its number in the race (a signed byte)
 *   car +0x2430 its vehicle (0 for another player's car: then the race's
 *               table's, 0x0055EFEC + 0x30 x the car's number): +0x00 the
 *               class (0x004DDF00 this PC's player, 0x004DDF70 an AI's,
 *               0x004DE130 another player's), +0xB0 its velocity (m/s),
 *               +0x210 crashing (a byte), +0x13F4 its car
 *   0x001AF450(0x0055E948, vehicle, the car's number, 0, 0): the car crashes
 *
 * A shot is drawn as a disc of its colour over the race's picture, after the
 * HUD (0x001A0790): GS registers in a 2D batch of the game's, as its
 * builders make them (widescreen.cpp) - where the camera sees the shot's place,
 * as large as a ball of 0.7 m there. Nothing hides it: seen through walls.
 *
 * B3_MK_LOG=1 logs every shot; B3_MK_MARK=1 draws a disc on every car (the
 * drawing's test); B3_MK_TEST=FRAME:WHAT,... does at a frame
 * what a player would (green, red, blue, back: fired; self: this car
 * crashed; boost: the bar filled; cars: the race's cars logged) - a scripted
 * run's; +FRAME counts from the race's first frame.
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ps2host/sockets.h"
#include "ps2host/bindings.h"
#include "ps2host/host.h"
#include "ps2host/run.h"
#include "ps2host/settings.h"

bool ControlsRacing();              // controls.cpp
bool ControlsHeld(int input);       // controls.cpp: the DualShock 2 the bindings make, racing
// graphics.cpp: a place of the world on the race's picture
bool ProjectToPicture(const float* world, float* x, float* y, float* depth, float* per_metre);

namespace {

namespace bindings = ps2host::bindings;

const bool kLog = std::getenv("B3_MK_LOG") != nullptr;

// ------------------------------------------------------------ the game's memory

constexpr u32 kCarCount = 0x0064D37Cu, kCarList = 0x0064D388u;
constexpr u32 kCarPlace = 0x30u, kCarAt = 0x20u, kCarBoostSize = 0x11C0u, kCarBoost = 0x11C4u, kCarNumber = 0x19ACu,
              kCarVehicle = 0x2430u;
constexpr u32 kVehicleVelocity = 0xB0u, kVehicleCrashing = 0x210u, kVehicleCar = 0x13F4u;
constexpr u32 kClassPlayer = 0x004DDF00u, kClassAi = 0x004DDF70u, kClassOther = 0x004DE130u;
constexpr u32 kVehicles = 0x0055EFECu, kVehiclesStep = 0x30u;   // the race's vehicles, by the car's number
constexpr u32 kCrash = 0x001AF450u, kCrashes = 0x0055E948u;
constexpr int kMaxCars = 8;

struct Vec {
    float x = 0, y = 0, z = 0;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float Length(Vec a) { return std::sqrt(Dot(a, a)); }
Vec Unit(Vec a) {
    const float l = Length(a);
    return l > 1e-4f ? a * (1.0f / l) : Vec{0, 0, 1};
}
Vec Flat(Vec a) { return {a.x, 0, a.z}; }

float F32(u32 a) {
    const u32 b = generated::ReadU32(a);
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
void WriteF32(u32 a, float f) {
    u32 b;
    std::memcpy(&b, &f, 4);
    generated::Write32(a, b);
}
Vec Vec3(u32 a) { return {F32(a), F32(a + 4), F32(a + 8)}; }
bool InRam(u32 a) { return a >= 0x00100000u && a < 0x02000000u - 0x3000u && (a & 3u) == 0; }

/* A car of the race, as this frame has it. */
struct Car {
    u32 car = 0, vehicle = 0, kind = 0;     // (kind: the vehicle's class)
    Vec place, at, velocity;
    bool Mine() const { return kind == kClassPlayer; }
    bool Ai() const { return kind == kClassAi; }
    bool Crashing() const { return generated::ReadU8(vehicle + kVehicleCrashing) != 0; }
};

/* The race's cars; none when the list is not a race's. */
std::vector<Car> Cars() {
    std::vector<Car> cars;
    const u32 count = generated::ReadU32(kCarCount);
    if (count == 0 || count > kMaxCars) return cars;
    for (u32 i = 0; i < count; ++i) {
        Car c;
        c.car = generated::ReadU32(kCarList + 4 * i);
        if (!InRam(c.car)) return {};
        // Its vehicle: the car's own word, or (another player's has none) the
        // race's table's, by its number.
        c.vehicle = generated::ReadU32(c.car + kCarVehicle);
        const int number = s8(generated::ReadU8(c.car + kCarNumber));
        if (!InRam(c.vehicle) && number >= 0 && number < kMaxCars)
            c.vehicle = generated::ReadU32(kVehicles + kVehiclesStep * u32(number));
        if (!InRam(c.vehicle) || generated::ReadU32(c.vehicle + kVehicleCar) != c.car) continue;
        c.kind = generated::ReadU32(c.vehicle);
        c.place = Vec3(c.car + kCarPlace);
        c.at = Vec3(c.car + kCarAt);
        c.velocity = Vec3(c.vehicle + kVehicleVelocity);
        cars.push_back(c);
    }
    return cars;
}

/* The car crashed, as the game's network code crashes one. */
void Crash(lifted::Context& c, const Car& car) {
    if (car.Crashing()) return;
    const lifted::Context saved = c;
    c.r[4] = kCrashes;
    c.r[5] = car.vehicle;
    c.r[6] = u64(s64(s8(generated::ReadU8(car.car + kCarNumber))));
    c.r[7] = 0;
    c.r[8] = 0;
    lifted::Call(c, kCrash, 0x001F43B0u);
    c = saved;
}

// ------------------------------------------------------------ the messages

/* "B3MK1 " and a line: HELLO (a PC of the lobby, to be sent the others'),
   F id kind x y z dx dy dz speed tx ty tz (a shot fired: where, its heading,
   the place of the car it is after - 0 0 0 none), H id (a shot that hit). */
constexpr const char kStampText[] = "B3MK1 ";
constexpr std::size_t kStampSize = sizeof kStampText - 1;
constexpr unsigned short kPort = 21801;

std::mutex g_lock;
std::vector<std::string> g_inbox;               // lines received, for the game's thread
struct Peer {
    sockaddr_in address{};
    std::chrono::steady_clock::time_point seen;
};
std::vector<Peer> g_peers;                      // serving: the lobby's other PCs
std::atomic<SOCKET> g_serving{INVALID_SOCKET};  // the lobby's discovery socket while this PC serves
std::atomic<SOCKET> g_following{INVALID_SOCKET};
sockaddr_in g_host{};
std::atomic<unsigned> g_follow{0};

void SendTo(SOCKET s, const std::string& datagram, const sockaddr_in& to) {
    sendto(s, datagram.data(), int(datagram.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
}

/* A line to the lobby's other PCs. */
void Send(const std::string& line) {
    const std::string datagram = kStampText + line;
    const SOCKET serving = g_serving.load();
    if (serving != INVALID_SOCKET) {
        std::lock_guard<std::mutex> hold(g_lock);
        for (const Peer& p : g_peers) SendTo(serving, datagram, p.address);
        return;
    }
    const SOCKET following = g_following.load();
    if (following != INVALID_SOCKET) SendTo(following, datagram, g_host);
}

std::vector<std::string> Received() {
    std::lock_guard<std::mutex> hold(g_lock);
    std::vector<std::string> lines;
    lines.swap(g_inbox);
    return lines;
}

// ------------------------------------------------------------ the shots

enum Kind { kGreen, kRed, kBlue, kKinds };
const char* const kNames[kKinds] = {"GREEN", "RED", "BLUE"};
constexpr float kCost[kKinds] = {0.25f, 0.5f, 1.0f};        // of the boost bar's size
constexpr float kLife[kKinds] = {6.0f, 12.0f, 20.0f};        // seconds
constexpr float kHitFlat = 3.2f, kHitHeight = 5.0f;          // metres: a car's half length, and a slope's
constexpr float kMuzzle = 5.0f;                              // ahead of the car's middle
constexpr float kSafe = 0.4f;                                // seconds a shot cannot hit the car it left

struct Shot {
    u32 id = 0;
    int kind = kGreen;
    Vec place, heading;
    float speed = 0, age = 0;
    bool mine = false;          // fired here: this PC decides for the AI's cars
    bool chasing = false;
    Vec target;                 // where the car it is after was last seen
};
std::vector<Shot> g_shots;
int g_weapon = kGreen;
u64 g_last_frame = 0;
std::string g_notice;
float g_notice_left = 0;
std::string g_badge;

void Notice(const std::string& text, float seconds = 2.0f) {
    g_notice = text;
    g_notice_left = seconds;
}

/* The car nearest PLACE, within REACH metres; -1 none. */
int Nearest(const std::vector<Car>& cars, Vec place, float reach) {
    int best = -1;
    float best_distance = reach;
    for (int i = 0; i < int(cars.size()); ++i) {
        const float d = Length(cars[i].place - place);
        if (d < best_distance) {
            best_distance = d;
            best = i;
        }
    }
    return best;
}

std::string Line(const Shot& s) {
    char text[200];
    std::snprintf(text, sizeof text, "F %08X %d %.2f %.2f %.2f %.4f %.4f %.4f %.1f %.2f %.2f %.2f", unsigned(s.id), s.kind,
                  s.place.x, s.place.y, s.place.z, s.heading.x, s.heading.y, s.heading.z, s.speed,
                  s.chasing ? s.target.x : 0.0f, s.chasing ? s.target.y : 0.0f, s.chasing ? s.target.z : 0.0f);
    return text;
}

/* The race's leader among CARS, this PC's player apart: the car farthest
   along the road is not known yet (the race's ranking is not found), so the
   one farthest ahead of ME by the way it faces; -1 none ahead. */
int Leader(const std::vector<Car>& cars, const Car& me) {
    int best = -1;
    float best_ahead = 0.0f;
    for (int i = 0; i < int(cars.size()); ++i) {
        if (cars[i].car == me.car) continue;
        const float ahead = Dot(cars[i].place - me.place, Unit(Flat(me.at)));
        if (ahead > best_ahead) {
            best_ahead = ahead;
            best = i;
        }
    }
    return best;
}

/* The car ahead of ME: the nearest within a quarter turn of where it faces. */
int Ahead(const std::vector<Car>& cars, const Car& me) {
    int best = -1;
    float best_distance = 400.0f;
    const Vec at = Unit(Flat(me.at));
    for (int i = 0; i < int(cars.size()); ++i) {
        if (cars[i].car == me.car) continue;
        const Vec to = cars[i].place - me.place;
        const float d = Length(to);
        if (d < best_distance && Dot(Unit(Flat(to)), at) > 0.7f) {
            best_distance = d;
            best = i;
        }
    }
    return best;
}

/* This PC's player fires KIND (BACK: a green one behind). False without
   the boost for it. */
bool Fire(const std::vector<Car>& cars, const Car& me, int kind, bool back, bool free_of_charge) {
    const float size = F32(me.car + kCarBoostSize), boost = F32(me.car + kCarBoost);
    const float cost = kCost[kind] * size;
    if (!free_of_charge) {
        if (!(size > 0.0f) || boost + 0.5f < cost) return false;
        WriteF32(me.car + kCarBoost, std::max(0.0f, boost - cost));
    }
    static u32 seed = u32(std::chrono::steady_clock::now().time_since_epoch().count()) | 1u;
    seed = seed * 1664525u + 1013904223u;
    Shot s;
    s.id = seed;
    s.kind = kind;
    s.mine = true;
    const Vec at = Unit(Flat(me.at)) * (back && kind == kGreen ? -1.0f : 1.0f);
    s.place = me.place + at * kMuzzle;
    s.heading = at;
    const float along = std::max(0.0f, Dot(me.velocity, at));
    s.speed = kind == kGreen ? std::max(along + 45.0f, 70.0f) : kind == kRed ? std::max(along + 30.0f, 80.0f)
                                                                           : std::max(along + 50.0f, 110.0f);
    const int after = kind == kRed ? Ahead(cars, me) : kind == kBlue ? Leader(cars, me) : -1;
    if (after >= 0) {
        s.chasing = true;
        s.target = cars[after].place;
    }
    g_shots.push_back(s);
    Send(Line(s));
    if (kLog)
        std::fprintf(stderr, "[mk] fired %s %08X at (%.1f %.1f %.1f) heading (%.2f %.2f) speed %.0f%s\n", kNames[kind],
                     unsigned(s.id), s.place.x, s.place.y, s.place.z, s.heading.x, s.heading.z, s.speed,
                     s.chasing ? ", after a car" : "");
    return true;
}

/* A line from another PC. */
void Take(const std::string& line) {
    if (line.rfind("F ", 0) == 0) {
        Shot s;
        unsigned id = 0;
        if (std::sscanf(line.c_str(), "F %x %d %f %f %f %f %f %f %f %f %f %f", &id, &s.kind, &s.place.x, &s.place.y,
                        &s.place.z, &s.heading.x, &s.heading.y, &s.heading.z, &s.speed, &s.target.x, &s.target.y,
                        &s.target.z) != 12)
            return;
        if (s.kind < 0 || s.kind >= kKinds || !(s.speed > 0.0f) || s.speed > 400.0f) return;
        s.id = id;
        s.heading = Unit(s.heading);
        s.chasing = s.target.x != 0.0f || s.target.y != 0.0f || s.target.z != 0.0f;
        for (const Shot& known : g_shots)
            if (known.id == s.id) return;
        if (g_shots.size() < 64) g_shots.push_back(s);
        if (kLog) std::fprintf(stderr, "[mk] another player's %s %08X\n", kNames[s.kind], id);
    } else if (line.rfind("H ", 0) == 0) {
        const u32 id = u32(std::strtoul(line.c_str() + 2, nullptr, 16));
        for (std::size_t i = 0; i < g_shots.size(); ++i)
            if (g_shots[i].id == id) {
                if (g_shots[i].mine) Notice("HIT!");
                g_shots.erase(g_shots.begin() + i);
                break;
            }
    }
}

/* Every shot a step of SECONDS further; the cars it reaches crashed, those
   this PC decides for. */
void Step(lifted::Context& c, const std::vector<Car>& cars, float seconds) {
    bool incoming = false;
    for (std::size_t i = 0; i < g_shots.size();) {
        Shot& s = g_shots[i];
        s.age += seconds;
        int after = -1;
        if (s.chasing) {
            // The car it is after, by where it was last: this PC's own view of it.
            after = Nearest(cars, s.target, 60.0f);
            if (after >= 0) {
                s.target = cars[after].place;
                s.heading = Unit(s.target - s.place);
                // Never outrun: always faster than the car it is after.
                s.speed = std::max(s.speed, Length(cars[after].velocity) + (s.kind == kBlue ? 40.0f : 25.0f));
            }
        }
        const Vec before = s.place;
        s.place = s.place + s.heading * (s.speed * seconds);
        if (!s.chasing) {
            // No road to follow: its height is the nearest car's, as the road rises.
            const int beside = Nearest(cars, s.place, 80.0f);
            if (beside >= 0) s.place.y += (cars[beside].place.y - s.place.y) * std::min(1.0f, 4.0f * seconds);
        }
        bool gone = s.age > kLife[s.kind];
        for (const Car& car : cars) {
            if (gone) break;
            const bool decides = car.Mine() || (car.Ai() && s.mine);
            // Its own car: only a green one, once it has left.
            if (car.Mine() && s.mine && (s.kind != kGreen || s.age < 2.0f)) continue;
            if (s.age < kSafe) continue;
            if (s.chasing && after >= 0 && cars[after].car != car.car) continue;
            // The step's segment against the car's middle.
            const Vec step = s.place - before, to = car.place - before;
            const float length2 = Dot(Flat(step), Flat(step));
            const float t = length2 > 1e-6f ? std::clamp(Dot(Flat(to), Flat(step)) / length2, 0.0f, 1.0f) : 0.0f;
            const Vec closest = before + step * t;
            const float flat = Length(Flat(car.place - closest)), height = std::fabs(car.place.y - closest.y);
            if (car.Mine() && flat < 90.0f && Dot(s.heading, car.place - s.place) > 0.0f) incoming = true;
            if (flat > kHitFlat || height > kHitHeight || !decides || car.Crashing()) continue;
            if (kLog)
                std::fprintf(stderr, "[mk] %s %08X hits car 0x%08X (%s) at (%.1f %.1f %.1f)\n", kNames[s.kind],
                             unsigned(s.id), unsigned(car.car), car.Mine() ? "this player's" : "an AI's", car.place.x,
                             car.place.y, car.place.z);
            Crash(c, car);
            char text[32];
            std::snprintf(text, sizeof text, "H %08X", unsigned(s.id));
            Send(text);
            Notice(car.Mine() ? std::string(kNames[s.kind]) + " SHOT: YOU ARE HIT!" : "HIT!");
            gone = true;
        }
        if (gone)
            g_shots.erase(g_shots.begin() + i);
        else
            ++i;
    }
    if (incoming && g_notice_left <= 0.0f) Notice("INCOMING!", 0.3f);
}

// ------------------------------------------------------------ the shots drawn
//
// The game's 2D batch (widescreen.cpp): GS packets appended in scratchpad,
// from [gp-0x6D20], the next free place [gp-0x5D98]; a block of registers
// (address + data: [gp-0x5D90] is 0xA while one is open, its tag at
// [gp-0x5D94], the tag's own words at 0x0067CEB0) takes one register an
// entry, 0x1FF entries at most before 0x0021A4F0 flushes it. The 2D's
// depth is [gp-0x5D70]; its places are the picture's 640 x 448, from
// (1728, 1824) in the GS's own.

constexpr u32 kBatchStart = 0xFFFF92E0u, kBatchNow = 0xFFFFA268u, kBatchTag = 0xFFFFA26Cu, kBatchMode = 0xFFFFA270u,
              kBatchDepth = 0xFFFFA290u;
constexpr u32 kBatchFlush = 0x0021A4F0u, kBatchBegin = 0x00219CA0u, kBatchEnd = 0x00219D50u, kRegistersTag = 0x0067CEB0u;
constexpr u64 kGsPrim = 0x00, kGsRgbaq = 0x01, kGsXyz2 = 0x05, kGsAlpha1 = 0x42;
constexpr int kDiscSides = 16;

struct Batch {
    lifted::Context& c;
    u32 gp;
    bool Usable() const {
        const u32 now = generated::ReadU32(gp + kBatchNow), start = generated::ReadU32(gp + kBatchStart);
        return start != 0 && now == 0;     // (no batch open: one of the mod's own, then)
    }
    /* Room for ENTRIES registers, and a block of registers open. */
    void Open(int entries) {
        const u32 now = generated::ReadU32(gp + kBatchNow) + 8u;
        const s32 used = s32((now - generated::ReadU32(gp + kBatchStart)) >> 4);
        if (0x1FF - used < entries + 2) {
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
    }
    /* A disc at (X, Y), the picture's 640 x 448, RX by RY. */
    void Disc(float x, float y, float rx, float ry, u32 rgb, u32 alpha) {
        Open(kDiscSides + 5);
        const u64 depth = u64(generated::ReadU32(gp + kBatchDepth)) << 32;
        const auto place = [&](float px, float py) {
            const s32 gx = s32(std::lround((std::clamp(px, -900.0f, 1500.0f) + 1728.0f) * 16.0f));
            const s32 gy = s32(std::lround((std::clamp(py, -900.0f, 1300.0f) + 1824.0f) * 16.0f));
            return u64(u32(gx) & 0xFFFFu) | (u64(u32(gy) & 0xFFFFu) << 16) | depth;
        };
        Push(0x44, kGsAlpha1);                   // (the source over what is there, by its alpha)
        Push(0x45, kGsPrim);                     // a fan, blended, no texture
        Push(u64(rgb & 0xFFFFFFu) | (u64(alpha) << 24) | (u64(0x3F800000u) << 32), kGsRgbaq);
        Push(place(x, y), kGsXyz2);
        for (int i = 0; i <= kDiscSides; ++i) {
            const float a = 6.2831853f * float(i) / float(kDiscSides);
            Push(place(x + rx * std::cos(a), y + ry * std::sin(a)), kGsXyz2);
        }
    }
};

constexpr u32 kColour[kKinds] = {0x3CC828u, 0x2828DCu, 0xFF6E3Cu};     // (0xBBGGRR: green, red, blue)
constexpr float kBall = 0.7f;                                         // a shot's radius, metres

/* A ball at PLACE, as the camera sees it. */
void Ball(Batch& batch, Vec place, u32 colour) {
    const float world[3] = {place.x, place.y + 0.5f, place.z};
    float x = 0, y = 0, depth = 0, per_metre = 0;
    if (!ProjectToPicture(world, &x, &y, &depth, &per_metre)) return;
    if (x < -0.2f || x > 1.2f || y < -0.2f || y > 1.2f) return;
    const float ry = std::clamp(kBall * per_metre * 448.0f, 2.0f, 120.0f);
    // The 2D's 640 is the picture's whole width, whatever its shape: a 4:3 disc there.
    const float rx = ry * (640.0f / 448.0f) / ps2host::PictureAspect();
    const float px = x * 640.0f, py = y * 448.0f;
    batch.Disc(px, py, rx * 1.25f, ry * 1.25f, 0x101010u, 0x70);
    batch.Disc(px, py, rx, ry, colour, 0x80);
    batch.Disc(px - rx * 0.3f, py - ry * 0.35f, rx * 0.3f, ry * 0.3f, 0xFFFFFFu, 0x50);
}

// ------------------------------------------------------------ a scripted run's

struct Scripted {
    u64 frame;
    bool from_race;             // (+FRAME: counted from the race's first frame)
    std::string what;
    bool done = false;
};
u64 g_race_from = 0;            // the race's first frame; 0 out of one
std::vector<Scripted>& Script() {
    static std::vector<Scripted> script = [] {
        std::vector<Scripted> out;
        const char* text = std::getenv("B3_MK_TEST");
        for (const char* p = text; p && *p;) {
            char* end = nullptr;
            const bool from_race = *p == '+';
            const u64 frame = std::strtoull(p + (from_race ? 1 : 0), &end, 10);
            if (*end != ':') break;
            const char* word = end + 1;
            const char* comma = std::strchr(word, ',');
            out.push_back({frame, from_race, comma ? std::string(word, comma) : std::string(word)});
            p = comma ? comma + 1 : nullptr;
        }
        return out;
    }();
    return script;
}

void Badge(const std::string& text) {
    if (text == g_badge) return;
    g_badge = text;
    ps2host::SetWindowBadge(text);
}

}  // namespace

/* The mod's frame (mods.cpp, the display's frame step): once a picture. */
void MkUltraFrame(lifted::Context& c) {
    const u64 frame = ps2host::FrameNumber();
    if (frame == g_last_frame) return;
    const float seconds = std::min(0.1f, float(frame - g_last_frame) / 60.0f);
    g_last_frame = frame;
    const std::vector<std::string> lines = Received();
    const bool on = ps2host::SettingOn("mod.mk_ultra", false) && std::getenv("PS2HOST_MODS_OFF") == nullptr;
    std::vector<Car> cars;
    if (on && ControlsRacing()) cars = Cars();
    const Car* me = nullptr;
    for (const Car& car : cars)
        if (car.Mine()) {
            me = &car;
            break;
        }
    if (!me) {
        // No race going (a menu, the pause screen): the shots wait; out of a race, gone.
        if (!on || !ControlsRacing()) {
            if (!on || generated::ReadU32(kCarCount) == 0) g_shots.clear();
        }
        if (g_race_from && generated::ReadU32(kCarCount) == 0) {
            g_race_from = 0;
            for (Scripted& s : Script())
                if (s.from_race) s.done = false;
        }
        Badge("");
        return;
    }
    if (!g_race_from) {
        g_race_from = frame;
        if (kLog) std::fprintf(stderr, "[mk] a race, from frame %llu\n", static_cast<unsigned long long>(frame));
    }
    for (const std::string& line : lines) Take(line);

    static bool fire_was = false, change_was = false;
    const bool fire = ControlsHeld(bindings::kR3), change = ControlsHeld(bindings::kSelect);
    if (change && !change_was) g_weapon = (g_weapon + 1) % kKinds;
    if (fire && !fire_was && !me->Crashing()) {
        if (!Fire(cars, *me, g_weapon, ControlsHeld(bindings::kL1), false)) Notice("NOT ENOUGH BOOST", 1.0f);
    }
    fire_was = fire;
    change_was = change;
    for (Scripted& s : Script()) {
        if (s.done || frame < s.frame + (s.from_race ? g_race_from : 0)) continue;
        s.done = true;
        std::fprintf(stderr, "[mk] frame %llu: %s\n", static_cast<unsigned long long>(frame), s.what.c_str());
        if (s.what == "green") Fire(cars, *me, kGreen, false, true);
        else if (s.what == "back") Fire(cars, *me, kGreen, true, true);
        else if (s.what == "red") Fire(cars, *me, kRed, false, true);
        else if (s.what == "blue") Fire(cars, *me, kBlue, false, true);
        else if (s.what == "paid") std::fprintf(stderr, "[mk] paid: %d\n", int(Fire(cars, *me, kGreen, false, false)));
        else if (s.what == "self") Crash(c, *me);
        else if (s.what == "boost") WriteF32(me->car + kCarBoost, F32(me->car + kCarBoostSize));
        else if (s.what == "empty") WriteF32(me->car + kCarBoost, 0.0f);
        else if (s.what == "cars") {
            const u32 count = generated::ReadU32(kCarCount);
            std::fprintf(stderr, "[mk]   the list: %u cars\n", unsigned(count));
            for (u32 i = 0; i < count && i < 8; ++i) {
                const u32 car = generated::ReadU32(kCarList + 4 * i);
                const u32 vehicle = InRam(car) ? generated::ReadU32(car + kCarVehicle) : 0;
                std::fprintf(stderr, "[mk]   list %u: car 0x%08X its vehicle 0x%08X, the table's 0x%08X\n", unsigned(i),
                             unsigned(car), unsigned(vehicle), unsigned(generated::ReadU32(kVehicles + kVehiclesStep * i)));
            }
            for (const Car& car : cars)
                std::fprintf(stderr, "[mk]   car 0x%08X vehicle 0x%08X class 0x%08X number %d at (%.1f %.1f %.1f) boost %.0f/%.0f\n",
                             unsigned(car.car), unsigned(car.vehicle), unsigned(car.kind),
                             int(s8(generated::ReadU8(car.car + kCarNumber))), car.place.x, car.place.y, car.place.z,
                             F32(car.car + kCarBoost), F32(car.car + kCarBoostSize));
        }
    }
    Step(c, cars, seconds);

    if (g_notice_left > 0.0f) g_notice_left -= seconds;
    const float size = F32(me->car + kCarBoostSize), boost = F32(me->car + kCarBoost);
    const bool ready = size > 0.0f && boost + 0.5f >= kCost[g_weapon] * size;
    Badge(g_notice_left > 0.0f ? g_notice
                               : std::string("MK ULTRA: ") + kNames[g_weapon] + (ready ? " READY" : " (NO BOOST)"));
}

/* The race's HUD drawn (controls.cpp, after 0x001A0790): the shots over it,
   in a batch of their own - begun and ended as the game's are (0x00219CA0
   sets the 2D's registers, 0x00219D50 sends the batch), the HUD's own being
   over by then. */
void MkUltraHud(lifted::Context& c) {
    static const bool mark = std::getenv("B3_MK_MARK") != nullptr;
    if (g_shots.empty() && !mark) return;
    if (!ps2host::SettingOn("mod.mk_ultra", false)) return;
    Batch batch{c, u32(c.r[28])};
    const bool usable = batch.Usable();
    if (kLog) {
        static int told = 0;
        if (told < 2) {
            ++told;
            std::fprintf(stderr, "[mk] the 2D batch after the HUD: from 0x%08X, at 0x%08X, mode %u: %s\n",
                         unsigned(generated::ReadU32(batch.gp + kBatchStart)),
                         unsigned(generated::ReadU32(batch.gp + kBatchNow)),
                         unsigned(generated::ReadU32(batch.gp + kBatchMode)), usable ? "drawn into" : "not usable");
        }
    }
    if (!usable) return;
    const lifted::Context saved = c;
    lifted::Call(c, kBatchBegin, 0x001A0790u);
    c = saved;
    int drawn = 0;
    for (const Shot& s : g_shots)
        if (drawn++ < 8) Ball(batch, s.place, kColour[s.kind]);
    if (mark)
        for (const Car& car : Cars()) Ball(batch, car.place + Vec{0, 1.5f, 0}, kColour[car.Mine() ? kGreen : kRed]);
    lifted::Call(c, kBatchEnd, 0x001A0790u);
    c = saved;
}

// ------------------------------------------------------------ the lobby's side (lan_lobby.cpp)

/* The lobby this PC serves: its discovery socket, the messages' way out
   (INVALID_SOCKET once it closes). */
void MkUltraServing(SOCKET s) {
    g_serving = s;
    std::lock_guard<std::mutex> hold(g_lock);
    g_peers.clear();
}

/* A datagram the serving PC's discovery port received: true if it is one of
   the mod's - kept for this PC's game and passed on to the lobby's others. */
bool MkUltraDatagram(SOCKET s, const char* data, int size, const sockaddr_in& from) {
    if (size < int(kStampSize) || std::memcmp(data, kStampText, kStampSize) != 0) return false;
    const std::string line(data + kStampSize, std::size_t(size) - kStampSize);
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> hold(g_lock);
    bool known = false;
    for (std::size_t i = 0; i < g_peers.size();) {
        Peer& p = g_peers[i];
        const bool same = p.address.sin_addr.s_addr == from.sin_addr.s_addr && p.address.sin_port == from.sin_port;
        if (same) {
            p.seen = now;
            known = true;
        } else if (now - p.seen > std::chrono::seconds(10)) {
            g_peers.erase(g_peers.begin() + i);
            continue;
        }
        ++i;
    }
    if (!known && g_peers.size() < 16) g_peers.push_back({from, now});
    if (line == "HELLO") return true;
    if (g_inbox.size() < 256) g_inbox.push_back(line);
    const std::string datagram(data, std::size_t(size));
    for (const Peer& p : g_peers)
        if (p.address.sin_addr.s_addr != from.sin_addr.s_addr || p.address.sin_port != from.sin_port)
            SendTo(s, datagram, p.address);
    return true;
}

/* Another PC's lobby joined, at IP: this PC says it is there every second
   and takes what the lobby passes on, until MkUltraLeave. */
void MkUltraFollow(u_long ip) {
    const unsigned generation = ++g_follow;
    std::thread([ip, generation] {
        const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return;
#ifdef _WIN32
        DWORD timeout = 50;
#else
        timeval timeout{0, 50000};
#endif
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        g_host = sockaddr_in{};
        g_host.sin_family = AF_INET;
        g_host.sin_port = htons(kPort);
        g_host.sin_addr.s_addr = ip;
        g_following = s;
        auto hello = std::chrono::steady_clock::now();
        while (g_follow == generation) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= hello) {
                SendTo(s, std::string(kStampText) + "HELLO", g_host);
                hello = now + std::chrono::seconds(1);
            }
            char data[256];
            const int got = recv(s, data, sizeof data, 0);
            if (got > int(kStampSize) && std::memcmp(data, kStampText, kStampSize) == 0) {
                std::lock_guard<std::mutex> hold(g_lock);
                if (g_inbox.size() < 256) g_inbox.emplace_back(data + kStampSize, std::size_t(got) - kStampSize);
            } else if (got < 0) {
                // (nothing within the wait, or the lobby's port closed: asked again)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        SOCKET mine = s;
        g_following.compare_exchange_strong(mine, INVALID_SOCKET);
        closesocket(s);
    }).detach();
}

void MkUltraLeave() { ++g_follow; }
