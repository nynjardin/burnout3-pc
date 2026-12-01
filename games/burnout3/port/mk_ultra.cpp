/*
 * MK ULTRA (PC SETTINGS > MODS): items thrown between the race's cars,
 * picked up from item boxes. Four of them:
 *
 *   GREEN   a shell straight on, whatever the road does; it bounces off the
 *           road's edges, a few times, and hits whoever is in its way - the
 *           car that fired it too
 *   RED     a shell along the road after the car ahead; the traffic in its
 *           way takes it; it turns no more over its last metres
 *   BLUE    a shell over the road and its traffic after the race's leader;
 *           the leader's own goes a green one's way
 *   BANANA  thrown 10 m, to lie on the road: the car that drives over it
 *           crashes; a shell that meets it ends with it
 *
 * each thrown behind with the left stick held straight down (a red one then after nobody;
 * a blue one always ahead).
 *
 * Rows of item boxes across the road, all the way round; driving through
 * one gives an item by the car's rank (Roll: the leader green shells and
 * bananas, never a red or a blue one; the further back, the more red ones;
 * a blue one only for the last), one held at a time and drawn over the car -
 * or fills the boost bar. Let go with FIRE (controls.cpp: R3 of the
 * DualShock 2 the game reads, which the race itself does not use).
 *
 * A shot is not an object of the game's: each PC of the race follows every
 * shot itself, from the message that fired it (its place, its heading, the
 * place of the car it is after), on the road as the game describes it
 * (mk_track.cpp), and each PC decides for the cars that are its own - its
 * player's, and the AI's cars for the PC that fired - that one is hit, and
 * crashes it with the game's own function, the one its network code crashes
 * a car with (0x001AF450). A shot that meets a vehicle of the traffic wrecks
 * it the way a car driving into it does (0x001B41D0) and throws it on: the PC
 * that fired decides, and tells the others. Nothing of the race's rules
 * changes. The boxes are where the road says, the same on every PC.
 *
 * The messages go beside the game's own, by the LAN lobby's discovery port
 * (lan_lobby.cpp, UDP 21801): the PC serving the lobby passes each one on to
 * the others. Out of a LAN game the shots are this PC's alone (the AI's cars
 * to aim at). The mod is a race setting: the serving player's for everyone
 * (lan_lobby.cpp, kRaceSettings).
 *
 * What the game's memory gives (NTSC-U; docs: the project's
 * course/voitures-et-crash.md):
 *   0x0064D37C  the race's cars, how many; 0x0064D388 their objects
 *   car +0x00   RenderWare's matrix: right, up, at (16 bytes each), +0x30 place
 *   car +0x10C0 its rank in the race (a byte, 1 the leader)
 *   car +0x11C0 the boost bar's size, +0x11C4 the boost in it
 *   car +0x19AC its number in the race (a signed byte)
 *   car +0x2430 its vehicle (0 for another player's car: then the race's
 *               table's, 0x0055EFEC + 0x30 x the car's number): +0x00 the
 *               class (0x004DDF00 this PC's player, 0x004DDF70 an AI's,
 *               0x004DE130 another player's), +0xB0 its velocity (m/s),
 *               +0x210 crashing (a byte), +0x13F4 its car
 *   0x001AF450(0x0055E948, vehicle, the car's number, 0, 0): the car crashes
 *
 * B3_MK_LOG=1 logs every shot; B3_MK_MARK=H draws a shell H metres over
 * every car, B3_MK_ROAD=1 one on each edge of the road ahead (the drawing's
 * tests); B3_MK_TEST=FRAME:WHAT,... does at a frame what a player would
 * (green, red, blue, back, side, red_back, banana, banana_back: thrown;
 * hold_green, hold_red, hold_blue, hold_banana: that item held; fire: FIRE
 * pressed; self: this car crashed; boost, empty: the bar; cars, road, lights,
 * roll: logged) - a scripted run's; +FRAME counts from the
 * race's first frame.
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
#include "ps2host/settings.h"
#include "mk_ultra.h"

bool ControlsRacing();              // controls.cpp
bool ControlsThrowBack();           // controls.cpp: the left stick straight down (the keyboard: LOOK BACK)
bool ControlsHeld(int input);       // controls.cpp: the DualShock 2 the bindings make, racing

namespace {

namespace bindings = ps2host::bindings;
using namespace mk;

// (what is thrown and what it hits, always in the log: a played test's record; B3_MK_QUIET=1 for none)
const bool kLog = std::getenv("B3_MK_QUIET") == nullptr;

/* The mod's setting: off or on (an older file's "items", "both", "boost": on). */
enum Mode { kOff, kOn };
Mode ModeNow() {
    if (std::getenv("PS2HOST_MODS_OFF")) return kOff;
    const std::string v = ps2host::Setting("mod.mk_ultra", "off");
    return v == "on" || v == "items" || v == "both" || v == "boost" ? kOn : kOff;
}

// ------------------------------------------------------------ the game's memory

constexpr u32 kCarCount = 0x0064D37Cu, kCarList = 0x0064D388u;
constexpr u32 kCarPlace = 0x30u, kCarAt = 0x20u, kCarRank = 0x10C0u, kCarBoostSize = 0x11C0u, kCarBoost = 0x11C4u,
              kCarNumber = 0x19ACu, kCarVehicle = 0x2430u;
constexpr u32 kVehicleVelocity = 0xB0u, kVehicleCrashing = 0x210u, kVehicleCar = 0x13F4u;
constexpr u32 kClassPlayer = 0x004DDF00u, kClassAi = 0x004DDF70u;
constexpr u32 kVehicles = 0x0055EFECu, kVehiclesStep = 0x30u;   // the race's vehicles, by the car's number
constexpr u32 kCrash = 0x001AF450u, kCrashes = 0x0055E948u;
constexpr int kMaxCars = 8;

/* A car of the race, as this frame has it. */
struct Car {
    u32 car = 0, vehicle = 0, kind = 0;     // (kind: the vehicle's class)
    Vec place, at, velocity;
    int rank = 0, number = -1;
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
        c.rank = generated::ReadU8(c.car + kCarRank);
        c.number = number;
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

/* A takedown, the game's own: VICTIM's car crashed by BY's. The race's mode
   (the object at *(*0x0051BA88 + 0x1B4)) is told as a collision that is one
   tells it: the function at +0x64 of its class, (mode, the victim's car, the
   other's) - a race's 0x003899E0 (the award, BY's boost bar a segment longer
   and filled), Road Rage's 0x0038C5D0 (that, and its count of takedowns).
   Before the crash, as the game does (0x0038C360). */
constexpr u32 kRaceModeAt = 0x0051BA88u, kModeTakedown = 0x64u;
void Takedown(lifted::Context& c, const Car& victim, const Car& by) {
    const u32 game = generated::ReadU32(kRaceModeAt);
    const u32 mode = InRam(game) ? generated::ReadU32(game + 0x1B4u) : 0;
    const u32 its_class = InRam(mode) ? generated::ReadU32(mode) : 0;
    const u32 function = InRam(its_class) ? generated::ReadU32(its_class + kModeTakedown) : 0;
    const bool known = function >= 0x00100000u && function < 0x00480000u && (function & 3u) == 0;
    if (kLog)
        std::fprintf(stderr, "[mk]   takedown: car 0x%08X by 0x%08X, mode 0x%08X class 0x%08X function 0x%08X%s\n",
                     unsigned(victim.car), unsigned(by.car), unsigned(mode), unsigned(its_class), unsigned(function),
                     known ? "" : " - none counted");
    if (!known || victim.car == by.car) return;
    const lifted::Context saved = c;
    c.r[4] = mode;
    c.r[5] = victim.car;
    c.r[6] = by.car;
    lifted::Call(c, function, 0x001F43B0u);
    c = saved;
}

// ------------------------------------------------------------ the traffic
//
// The race's collisions (0x0055EF70) keep a body for everything that can be
// hit: 0x30 bytes each from +0x70, how many at +0x1CB70 (0x0057BAE0) - its
// kind a byte at +0 (2 this PC's player, 0 another car of the race, 3 a
// vehicle of the traffic, 4 one of those wrecked, 5 the roadside's), its
// object at +0xC, its box at +0x10 (the least x, y, z) and +0x20 (the most).
// A traffic vehicle hit becomes a wreck with 0x001B41D0(collisions, body,
// the byte at 0x0064ED5C, the car that hit it - or -1, 1, 1, 1): it takes one
// of 64 wreck objects (0x00591C70, 0x2430 bytes each, wrecked a byte at
// +0x210; the game does not look whether one is left), the body's object
// from then on - a vehicle as the race's cars are, its velocity at +0xB0.

constexpr u32 kWorld = 0x0055EF70u, kBodies = kWorld + 0x70u, kBodyCount = kWorld + 0x1CB70u, kBodyStep = 0x30u;
constexpr u32 kBodyObject = 0xCu, kBodyLeast = 0x10u, kBodyMost = 0x20u;
constexpr u8 kBodyTraffic = 3, kBodyWreck = 4;
constexpr u32 kWrecks = 0x00591C70u, kWreckStep = 0x2430u, kWreckCount = 64, kWreckFrom = 0x0064ED5Cu;
constexpr u32 kTrafficWreck = 0x001B41D0u;

/* A vehicle of the traffic, as this frame has it. */
struct Civil {
    u32 body = 0;
    Vec middle, half;           // its box in the world: the middle, and half its sides
    float reach = 0;            // from its middle, level
};

u32 g_watched_body = 0;         // (B3_MK_LOG: the last wreck's body, followed a moment)
int g_watched_left = 0;

std::vector<Civil> Traffic() {
    std::vector<Civil> out;
    const u32 count = generated::ReadU32(kBodyCount);
    if (count == 0 || count > 2048) return out;
    for (u32 i = 0; i < count; ++i) {
        const u32 body = kBodies + kBodyStep * i;
        if (generated::ReadU8(body) != kBodyTraffic || !InRam(generated::ReadU32(body + kBodyObject))) continue;
        const Vec least = Vec3(body + kBodyLeast), most = Vec3(body + kBodyMost);
        Civil civil;
        civil.body = body;
        civil.middle = (least + most) * 0.5f;
        civil.half = (most - least) * 0.5f;
        civil.reach = std::clamp(0.5f * Length(Flat(most - least)), 1.5f, 9.0f);
        out.push_back(civil);
    }
    return out;
}

/* The traffic's vehicle wrecked, as a car driving into it wrecks it, and
   thrown the way of `push` (metres a second). False if it could not be. */
bool Wreck(lifted::Context& c, const Civil& civil, Vec push) {
    if (generated::ReadU8(civil.body) != kBodyTraffic) return false;
    bool room = false;
    for (u32 i = 0; i < kWreckCount && !room; ++i) room = generated::ReadU8(kWrecks + kWreckStep * i + kVehicleCrashing) == 0;
    if (!room) return false;
    const lifted::Context saved = c;
    c.r[4] = kWorld;
    c.r[5] = civil.body;
    c.r[6] = u64(s64(s8(generated::ReadU8(kWreckFrom))));
    c.r[7] = u64(s64(-1));
    c.r[8] = 1;
    c.r[9] = 1;
    c.r[10] = 1;
    lifted::Call(c, kTrafficWreck, 0x001F43B0u);
    c = saved;
    if (generated::ReadU8(civil.body) != kBodyWreck) return false;
    const u32 wreck = generated::ReadU32(civil.body + kBodyObject);
    if (wreck < kWrecks || wreck >= kWrecks + kWreckStep * kWreckCount) return true;
    const Vec velocity = Vec3(wreck + kVehicleVelocity) + push;
    WriteF32(wreck + kVehicleVelocity, velocity.x);
    WriteF32(wreck + kVehicleVelocity + 4, velocity.y);
    WriteF32(wreck + kVehicleVelocity + 8, velocity.z);
    if (kLog) {
        std::fprintf(stderr, "[mk]   wreck 0x%08X, thrown at (%.1f %.1f %.1f) m/s\n", unsigned(wreck), velocity.x, velocity.y,
                     velocity.z);
        g_watched_body = civil.body;
        g_watched_left = 50;
    }
    return true;
}

// ------------------------------------------------------------ the messages

/* "B3MK2 " and a line: HELLO (a PC of the lobby, to be sent the others'),
   F id kind x y z dx dy dz speed car (a shot fired: where, its heading, the
   race number of the car it is after - -1 none), H id (a shot that hit),
   T id x y z dx dy dz (a shot that hit the traffic's vehicle there, going
   that way), B number (an item box taken: gone for a while). */
constexpr const char kStampText[] = "B3MK6 ";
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

enum Kind { kGreen, kRed, kBlue, kBanana, kKinds, kBoostItem = kKinds };     // (kBoostItem: a box's, never held)
const char* const kNames[kKinds] = {"GREEN SHELL", "RED SHELL", "BLUE SHELL", "BANANA"};
constexpr int kModelOf[kKinds] = {kModelGreen, kModelRed, kModelBlue, kModelBanana};
constexpr float kLife[kKinds] = {14.0f, 20.0f, 40.0f, 60.0f};    // seconds
constexpr int kBounces = 5;                                  // a shell's, off the road's edges
constexpr float kThrow = 10.0f, kThrowAhead = 20.0f;         // a banana's: metres from the car, behind and ahead
constexpr float kThrowTime = 0.4f, kOwnBanana = 1.0f;        // seconds in the air; seconds its own car is safe from it
constexpr float kGlance = 0.2f;                              // (the sine of 12 degrees) into an edge less than this: no bounce
constexpr float kBananaReach = 1.6f;                         // metres: a shell this near a banana ends with it
constexpr float kCarLong = 2.3f, kCarWide = 1.0f;            // metres: half a car, lengthways and sideways
constexpr float kCivilWide = 1.25f;                          // half the widest of the traffic's vehicles
constexpr float kShell = 0.75f;                              // a shot's own reach
constexpr float kBig = 1.5f;                                 // a shot drawn this many times its model's size
constexpr float kHitHeight = 5.0f;                           // a slope's
constexpr float kBlueHigh = 3.0f;                            // a chasing blue one flies this far over the road
constexpr float kStraight = 5.0f;                            // metres from its car's body: a red one turns no more
constexpr float kBurst = 0.6f;                               // seconds a hit's burst lasts
constexpr float kMuzzle = 5.0f;                              // ahead of the car's middle
constexpr float kSafe = 0.4f;                                // seconds a shot cannot hit the car it left
constexpr float kEdge = 0.6f;                                // a shot's middle no nearer the road's edge
constexpr float kClose = 35.0f;                              // metres: a chasing shot leaves the road for its car

struct Shot {
    u32 id = 0;
    int kind = kGreen;
    Vec place, heading;
    float speed = 0, age = 0;
    bool mine = false;          // fired here: this PC decides for the AI's cars
    bool chasing = false;
    bool dead = false;          // (ended by another shot's step: gone at its own)
    Vec from;                   // a banana's: where it was thrown from
    bool Lying() const { return kind == kBanana && age >= kThrowTime; }
    float heard = -1;           // how far it was heard from, the frame before (-1: not yet)
    int after = -1;             // the car it is after: its number in the race (the same on every PC)
    int by = -1;                // the car that fired it: its number
    Vec target;                 // where that car was last seen
    // On the road (mk_track.cpp): where, and how fast along and across it.
    bool on_road = false;
    RoadPlace road;
    float along = 0, across = 0;
    int bounces = 0;
};
std::vector<Shot> g_shots;
struct Thrown {
    Vec place, push;
};
std::vector<Thrown> g_thrown;   // the traffic's vehicles another PC's shot hit: wrecked here in the next step
struct Burst {
    Vec place;
    float age = 0;
};
std::vector<Burst> g_bursts;    // the hits, a moment each
std::vector<int> g_taken;       // the cars (their numbers) another PC says this PC's shots hit: its takedowns, at the next step
constexpr float kCivilHeight = 3.0f;        // metres: a shot under or over a vehicle misses it
int g_item = -1;                // the item held, -1 none
u64 g_last_frame = 0;
double g_clock = 0;             // seconds of race, for what turns
std::string g_notice;
float g_notice_left = 0;
std::string g_badge;
Vec g_me;                       // this PC's car, the last frame of a race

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

/* A shot put on the road, if it is near enough to it: its speed along and
   across from its heading. */
void OnRoad(Shot& s) {
    s.on_road = false;
    if (!TrackSections()) return;
    float off = 0;
    s.road = TrackLocate(s.place, -1, &off);
    if (off > 10.0f) return;
    Vec along, across;
    float half = 0;
    TrackWorld(s.road, &along, &across, &half);
    s.road.across = std::clamp(s.road.across, -(half - kEdge), half - kEdge);
    s.along = s.speed * Dot(s.heading, along);
    s.across = s.speed * Dot(s.heading, across);
    s.on_road = true;
}

std::string Line(const Shot& s) {
    char text[200];
    // (a banana: where it lands)
    const Vec at = s.kind == kBanana ? s.target : s.place;
    std::snprintf(text, sizeof text, "F %08X %d %.2f %.2f %.2f %.4f %.4f %.4f %.1f %d %d", unsigned(s.id), s.kind, at.x,
                  at.y, at.z, s.heading.x, s.heading.y, s.heading.z, s.speed, s.chasing ? s.after : -1, s.by);
    return text;
}

/* The race's leader, this PC's player apart (its own shot is not for
   itself): the best rank among the others; -1 none. */
int Leader(const std::vector<Car>& cars, const Car& me) {
    int best = -1;
    for (int i = 0; i < int(cars.size()); ++i)
        if (cars[i].car != me.car && cars[i].rank > 0 && (best < 0 || cars[i].rank < cars[best].rank)) best = i;
    return best;
}

/* The car ahead of ME: the one a rank better, if it is within reach; else
   the nearest within a quarter turn of where this one faces. */
int Ahead(const std::vector<Car>& cars, const Car& me) {
    for (int i = 0; i < int(cars.size()); ++i)
        if (cars[i].car != me.car && me.rank > 1 && cars[i].rank == me.rank - 1 && Length(cars[i].place - me.place) < 600.0f)
            return i;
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

/* This PC's player fires KIND (BACK: behind - a shell then after nobody; a
   blue one always ahead). */
void Fire(const std::vector<Car>& cars, const Car& me, int kind, bool back) {
    static u32 seed = u32(std::chrono::steady_clock::now().time_since_epoch().count()) | 1u;
    seed = seed * 1664525u + 1013904223u;
    Shot s;
    s.id = seed;
    s.kind = kind;
    s.mine = true;
    s.by = me.number;
    const bool behind = back && kind != kBlue;
    const Vec at = Unit(Flat(me.at)) * (behind ? -1.0f : 1.0f);
    s.place = me.place + at * kMuzzle;
    s.heading = at;
    const float along = std::max(0.0f, Dot(me.velocity, at));
    if (kind == kBanana) {
        // Thrown to lie on the road: behind the car, or ahead of where the car will be.
        s.speed = 1.0f;
        s.from = me.place;
        s.target = me.place + at * (behind ? kThrow : kThrowAhead + along * kThrowTime);
        float off = 0;
        const RoadPlace road = TrackLocate(s.target, -1, &off);
        if (TrackSections() && off < 10.0f) s.target.y = TrackWorld(road).y;
        s.place = s.from;
        g_shots.push_back(s);
        Send(Line(s));
        if (kLog)
            std::fprintf(stderr, "[mk] thrown BANANA %08X to (%.1f %.1f %.1f)\n", unsigned(s.id), s.target.x, s.target.y,
                         s.target.z);
        return;
    }
    s.speed = kind == kGreen ? std::max(along + 45.0f, 70.0f) : kind == kRed ? std::max(along + 30.0f, 80.0f)
                                                                           : std::max(along + 50.0f, 110.0f);
    // It leaves the car the car's own way: what the car slides sideways, the shot does too (seen
    // from the car, it goes straight out of its nose).
    {
        const Vec side{-at.z, 0, at.x};
        const Vec way = at * s.speed + side * Dot(me.velocity, side);
        s.speed = Length(way);
        s.heading = Unit(way);
    }
    // (the leader's own blue one is after nobody: a green one's way)
    const int after = behind ? -1 : kind == kRed ? Ahead(cars, me) : kind == kBlue && me.rank != 1 ? Leader(cars, me) : -1;
    if (after >= 0) {
        s.chasing = true;
        s.after = cars[after].number;
        s.target = cars[after].place;
    }
    OnRoad(s);
    g_shots.push_back(s);
    Send(Line(s));
    if (kLog)
        std::fprintf(stderr, "[mk] fired %s %08X at (%.1f %.1f %.1f) heading (%.2f %.2f) speed %.0f%s%s\n", kNames[kind],
                     unsigned(s.id), s.place.x, s.place.y, s.place.z, s.heading.x, s.heading.z, s.speed,
                     s.chasing ? ", after a car" : ", after nobody", s.on_road ? ", on the road" : "");
    if (kLog && s.chasing)
        std::fprintf(stderr, "[mk]   after car number %d, rank %d, %.0f m away; this car's rank %d of %zu\n", s.after,
                     cars[after].rank, Length(cars[after].place - me.place), me.rank, cars.size());
}

// ------------------------------------------------------------ the item boxes

struct Box {
    Vec place;
    float hidden = 0;           // seconds until it is back
};
std::vector<Box> g_boxes;
constexpr float kBoxBack = 6.0f, kBoxReach = 2.6f;

/* Rows of four from one side of the road to the other, every 600 m or so
   all the way round - the same on every PC, the road being the game's. */
void PlaceBoxes() {
    g_boxes.clear();
    const int sections = TrackSections();
    if (sections < 100) return;
    const int rows = std::max(3, sections / 100);
    for (int r = 0; r < rows; ++r) {
        const float along = 25.0f + float(r) * float(sections) / float(rows);
        float half = 0;
        TrackWorld({along, 0}, nullptr, nullptr, &half);
        for (int k = 0; k < 4; ++k) {
            Box b;
            b.place = TrackWorld({along, (half - 1.5f) * (-1.0f + float(k) * 2.0f / 3.0f)}) + Vec{0, 1.0f, 0};
            g_boxes.push_back(b);
        }
    }
    if (kLog) std::fprintf(stderr, "[mk] %zu item boxes in %d rows\n", g_boxes.size(), rows);
}

/* What a box gives a car of RANK among CARS. The leader: green shells
   mostly, bananas, a little boost - never a red or a blue one. The last: a
   red shell, a blue one or boost, nothing else. Between them: the further
   back, the more red ones and boost, the fewer green ones and bananas. */
int Roll(int rank, int cars) {
    static u32 seed = u32(std::chrono::steady_clock::now().time_since_epoch().count()) * 2654435761u | 1u;
    seed = seed * 1664525u + 1013904223u;
    const bool first = rank <= 1, last = !first && rank >= cars;
    const float back = cars > 1 ? std::clamp(float(rank - 1) / float(cars - 1), 0.0f, 1.0f) : 0.0f;
    const float weight[kKinds + 1] = {
        first ? 55.0f : last ? 0.0f : 40.0f - 15.0f * back,     // green
        first ? 0.0f : last ? 40.0f : 10.0f + 35.0f * back,     // red
        last ? 35.0f : 0.0f,                                    // blue
        first ? 30.0f : last ? 0.0f : 20.0f - 10.0f * back,     // banana
        first ? 4.0f : last ? 25.0f : 8.0f + 27.0f * back,      // boost
    };
    float all = 0;
    for (const float w : weight) all += w;
    float roll = float(seed >> 8) / float(1u << 24) * all;
    for (int k = 0; k < kKinds; ++k) {
        if (roll < weight[k]) return k;
        roll -= weight[k];
    }
    return kBoostItem;
}

/* A line from another PC. */
void Take(const std::string& line) {
    if (line.rfind("F ", 0) == 0) {
        Shot s;
        unsigned id = 0;
        if (std::sscanf(line.c_str(), "F %x %d %f %f %f %f %f %f %f %d %d", &id, &s.kind, &s.place.x, &s.place.y, &s.place.z,
                        &s.heading.x, &s.heading.y, &s.heading.z, &s.speed, &s.after, &s.by) != 11)
            return;
        if (s.kind < 0 || s.kind >= kKinds || !(s.speed > 0.0f) || s.speed > 400.0f) return;
        s.id = id;
        s.heading = Unit(s.heading);
        s.chasing = s.after >= 0;
        s.target = s.place;
        for (const Shot& known : g_shots)
            if (known.id == s.id) return;
        if (s.kind == kBanana) {
            s.chasing = false;
            s.from = s.target - s.heading * kThrow;
            s.place = s.from;
        } else {
            OnRoad(s);
        }
        if (g_shots.size() < 64) g_shots.push_back(s);
        if (kLog) std::fprintf(stderr, "[mk] another player's %s %08X\n", kNames[s.kind], id);
    } else if (line.rfind("H ", 0) == 0) {
        const u32 id = u32(std::strtoul(line.c_str() + 2, nullptr, 16));
        for (std::size_t i = 0; i < g_shots.size(); ++i)
            if (g_shots[i].id == id) {
                if (g_shots[i].mine) {
                    Notice("HIT!");
                    // (the car hit: its number follows the shot's - a takedown of this PC's player)
                    int number = -1;
                    if (std::sscanf(line.c_str() + 2, "%*x %d", &number) == 1 && number >= 0 && g_taken.size() < 8)
                        g_taken.push_back(number);
                }
                g_bursts.push_back({g_shots[i].place});
                g_shots.erase(g_shots.begin() + i);
                break;
            }
    } else if (line.rfind("T ", 0) == 0) {
        unsigned id = 0;
        Thrown t;
        if (std::sscanf(line.c_str(), "T %x %f %f %f %f %f %f", &id, &t.place.x, &t.place.y, &t.place.z, &t.push.x, &t.push.y,
                        &t.push.z) != 7 || Length(t.push) > 120.0f)
            return;
        for (std::size_t i = 0; i < g_shots.size(); ++i)
            if (g_shots[i].id == id) {
                g_shots.erase(g_shots.begin() + i);
                break;
            }
        if (g_thrown.size() < 16) g_thrown.push_back(t);
        g_bursts.push_back({t.place});
    } else if (line.rfind("X ", 0) == 0) {
        // A shell and a banana that met.
        unsigned shell = 0, banana = 0;
        if (std::sscanf(line.c_str(), "X %x %x", &shell, &banana) != 2) return;
        for (std::size_t i = 0; i < g_shots.size();) {
            if (g_shots[i].id == shell || g_shots[i].id == banana) {
                if (g_shots[i].id == banana) g_bursts.push_back({g_shots[i].place});
                g_shots.erase(g_shots.begin() + i);
            } else {
                ++i;
            }
        }
    } else if (line.rfind("B ", 0) == 0) {
        const unsigned long box = std::strtoul(line.c_str() + 2, nullptr, 10);
        if (box < g_boxes.size()) g_boxes[box].hidden = kBoxBack;
    }
}

/* A shot a step of SECONDS further: along the road if it is on it, bouncing
   off its edges; else straight on. False once it is spent. */
bool Move(Shot& s, const std::vector<Car>& cars, float seconds, int* after_out) {
    s.age += seconds;
    if (s.age > kLife[s.kind]) return false;
    *after_out = -1;
    if (s.kind == kBanana) {
        // Through the air, then where it fell.
        const float t = std::min(1.0f, s.age / kThrowTime);
        s.place = s.from + (s.target - s.from) * t;
        s.place.y += 2.0f * std::sin(3.1415927f * t);
        return true;
    }
    int after = -1;
    if (s.chasing) {
        // The car it is after, as this PC sees it.
        for (int i = 0; i < int(cars.size()); ++i)
            if (cars[i].number == s.after) after = i;
        if (after >= 0) {
            s.target = cars[after].place;
            // Never outrun: always faster than the car it is after.
            s.speed = std::max(s.speed, Length(cars[after].velocity) + (s.kind == kBlue ? 40.0f : 25.0f));
        }
    }
    *after_out = after;
    // A red one about to hit turns no more: straight on, its car's to dodge - and anyone's after that.
    if (s.kind == kRed && after >= 0 && Length(Flat(s.target - s.place)) < kStraight + kCarLong) {
        // (at where its car will be when it gets there, going on as it goes: a car that does nothing is hit)
        const Vec to = Flat(s.target - s.place), run = Flat(cars[after].velocity);
        const float closing = std::max(10.0f, s.speed - Dot(run, Unit(to)));
        s.heading = Unit(to + run * (Length(to) / closing));
        s.chasing = false;
        s.bounces = 0;
        after = -1;
        *after_out = -1;
    }
    const bool close = after >= 0 && Length(s.target - s.place) < kClose;
    if (s.on_road && !s.chasing) {
        // After nobody: straight on, whatever the road does, and off its edges.
        s.heading = Unit(Flat(s.heading));
        // (its place its own: the road says only how far across it is, and how high)
        Vec next = s.place + s.heading * (s.speed * seconds);
        RoadPlace to = TrackLocate(next, s.road.along);
        Vec across;
        float half = 0;
        TrackWorld(to, nullptr, &across, &half);
        const float room = std::max(0.2f, half - kEdge);
        if (std::fabs(to.across) > room) {
            const float out = Dot(s.heading, across);
            const float over = to.across - (to.across > 0 ? room : -room);
            next = next - across * over;
            to.across -= over;
            if ((out > 0) == (to.across > 0)) {
                // Off the edge - or, barely into it (a bend's outer edge), along it: no bounce counted.
                const bool glancing = std::fabs(out) < kGlance;
                s.heading = Unit(Flat(s.heading - across * ((glancing ? 1.0f : 2.0f) * out)));
                if (!glancing && ++s.bounces > kBounces) return false;
            }
        }
        s.road = to;
        next.y = TrackWorld(to).y;
        s.place = next;
        return true;
    }
    if (s.on_road && !close) {
        Vec along, across;
        float half = 0, length = 1;
        TrackWorld(s.road, &along, &across, &half, &length);
        if (s.chasing && after >= 0) {
            // Along the road towards its car, and across to the car's side of it.
            const RoadPlace to = TrackLocate(s.target, s.road.along);
            s.along = TrackAhead(s.road.along, to.along) >= 0 ? s.speed : -s.speed;
            const float aim = s.kind == kBlue ? 0.0f : to.across;
            s.across = std::clamp((aim - s.road.across) * 1.5f, -15.0f, 15.0f);
        } else if (s.chasing) {
            s.along = s.along >= 0 ? s.speed : -s.speed;
            s.across = 0;
        }
        s.road.along = TrackWrap(s.road.along + s.along * seconds / length);
        s.road.across += s.across * seconds;
        const float room = std::max(0.2f, half - kEdge);
        if (std::fabs(s.road.across) > room) s.road.across = s.road.across > 0 ? room : -room;
        s.place = TrackWorld(s.road, &along, &across);
        // (a blue one over the traffic, until it comes down on its car)
        if (s.kind == kBlue) s.place.y += kBlueHigh;
        s.heading = Unit(along * s.along + across * s.across);
        return true;
    }
    if (close) s.heading = Unit(s.target - s.place);
    s.place = s.place + s.heading * (s.speed * seconds);
    if (s.on_road) {
        s.road = TrackLocate(s.place, s.road.along);
    } else if (!s.chasing) {
        // No road to follow: its height is the nearest car's, as the ground rises.
        const int beside = Nearest(cars, s.place, 80.0f);
        if (beside >= 0) s.place.y += (cars[beside].place.y - s.place.y) * std::min(1.0f, 4.0f * seconds);
    }
    return true;
}

/* Whether the step FROM - TO goes through a vehicle, seen from above: a box
   about MIDDLE, HALF_LONG the WAY it faces and HALF_WIDE across. */
bool Through(Vec from, Vec to, Vec middle, Vec way, float half_long, float half_wide) {
    Vec f = Flat(way);
    if (Length(f) < 1e-3f) {
        f = Vec{0, 0, 1};
        half_wide = half_long;
    }
    f = Unit(f);
    const Vec side{-f.z, 0, f.x};
    const Vec a = Flat(from - middle), b = Flat(to - middle);
    const float start[2] = {Dot(a, f), Dot(a, side)};
    const float step[2] = {Dot(b, f) - start[0], Dot(b, side) - start[1]};
    const float half[2] = {half_long, half_wide};
    float t0 = 0, t1 = 1;
    for (int k = 0; k < 2; ++k) {
        if (std::fabs(step[k]) < 1e-6f) {
            if (std::fabs(start[k]) > half[k]) return false;
            continue;
        }
        float in = (-half[k] - start[k]) / step[k], out = (half[k] - start[k]) / step[k];
        if (in > out) std::swap(in, out);
        t0 = std::max(t0, in);
        t1 = std::min(t1, out);
        if (t0 > t1) return false;
    }
    return true;
}

/* Every shot a step of SECONDS further; the cars it reaches crashed, those
   this PC decides for. */
void Step(lifted::Context& c, const std::vector<Car>& cars, float seconds) {
    bool incoming = false;
    std::vector<Civil> traffic;
    if (!g_shots.empty() || !g_thrown.empty()) traffic = Traffic();
    // Another PC's shot hit the traffic there: this PC's vehicle nearest that place, wrecked the same.
    for (const Thrown& t : g_thrown) {
        const Civil* nearest = nullptr;
        float best = 15.0f;
        for (const Civil& civil : traffic) {
            const float d = Length(civil.middle - t.place);
            if (d < best && generated::ReadU8(civil.body) == kBodyTraffic) {
                best = d;
                nearest = &civil;
            }
        }
        if (nearest) Wreck(c, *nearest, t.push);
    }
    g_thrown.clear();
    // This PC's shots that hit another PC's car: this player's takedowns.
    for (const int number : g_taken) {
        const Car* victim = nullptr;
        const Car* me = nullptr;
        for (const Car& car : cars) {
            if (car.number == number) victim = &car;
            if (car.Mine()) me = &car;
        }
        if (victim && me && !victim->Mine()) Takedown(c, *victim, *me);
    }
    g_taken.clear();
    if (g_watched_left > 0 && --g_watched_left % 10 == 0) {
        const Vec middle = (Vec3(g_watched_body + kBodyLeast) + Vec3(g_watched_body + kBodyMost)) * 0.5f;
        std::fprintf(stderr, "[mk]   the wreck: body kind %u at (%.1f %.1f %.1f)\n", unsigned(generated::ReadU8(g_watched_body)),
                     middle.x, middle.y, middle.z);
    }
    for (std::size_t i = 0; i < g_shots.size();) {
        Shot& s = g_shots[i];
        const Vec before = s.place;
        int after = -1;
        bool gone = s.dead || !Move(s, cars, seconds, &after);
        // A shell that meets a banana ends with it: the PC that fired the shell decides, and tells the others.
        if (!gone && s.mine && s.kind != kBanana) {
            for (Shot& banana : g_shots) {
                if (!banana.Lying() || banana.dead) continue;
                const Vec step = s.place - before, to = banana.place - before;
                const float length2 = Dot(Flat(step), Flat(step));
                const float t = length2 > 1e-6f ? std::clamp(Dot(Flat(to), Flat(step)) / length2, 0.0f, 1.0f) : 0.0f;
                const Vec closest = before + step * t;
                if (Length(Flat(banana.place - closest)) > kBananaReach || std::fabs(banana.place.y - closest.y) > 2.0f)
                    continue;
                char text[48];
                std::snprintf(text, sizeof text, "X %08X %08X", unsigned(s.id), unsigned(banana.id));
                Send(text);
                if (kLog) std::fprintf(stderr, "[mk] %s %08X meets banana %08X\n", kNames[s.kind], unsigned(s.id), unsigned(banana.id));
                g_bursts.push_back({banana.place});
                banana.dead = true;
                gone = true;
                break;
            }
        }
        for (const Car& car : cars) {
            if (gone) break;
            const bool decides = car.Mine() || (car.Ai() && s.mine);
            // Its own car: only a shot after nobody, once it has left.
            if (car.Mine() && s.mine && (s.chasing || s.age < (s.kind == kBanana ? kOwnBanana : 2.0f))) continue;
            // (a moment to leave the car that fired it; the others it can hit at once)
            if ((s.age < kSafe && (s.by < 0 || car.number == s.by)) || (s.kind == kBanana && !s.Lying())) continue;
            if (s.chasing && after >= 0 && cars[after].car != car.car) continue;
            // The step's segment against the car's middle.
            const Vec step = s.place - before, to = car.place - before;
            const float length2 = Dot(Flat(step), Flat(step));
            const float t = length2 > 1e-6f ? std::clamp(Dot(Flat(to), Flat(step)) / length2, 0.0f, 1.0f) : 0.0f;
            const Vec closest = before + step * t;
            const float flat = Length(Flat(car.place - closest)), height = std::fabs(car.place.y - closest.y);
            if (car.Mine() && s.kind != kBanana && flat < 90.0f && Dot(s.heading, car.place - s.place) > 0.0f) incoming = true;
            if (height > kHitHeight || !decides || car.Crashing()) continue;
            if (!Through(before, s.place, car.place, car.at, kCarLong + kShell, kCarWide + kShell)) continue;
            if (kLog)
                std::fprintf(stderr, "[mk] %s %08X hits car 0x%08X (%s) at (%.1f %.1f %.1f), %d bounces\n", kNames[s.kind],
                             unsigned(s.id), unsigned(car.car), car.Mine() ? "this player's" : "an AI's", car.place.x,
                             car.place.y, car.place.z, s.bounces);
            // An AI's car hit by this player's shot: this player's takedown. (Its own car: a crash, no more.)
            if (s.mine && !car.Mine())
                for (const Car& mine : cars)
                    if (mine.Mine()) Takedown(c, car, mine);
            Crash(c, car);
            g_bursts.push_back({car.place});
            char text[40];
            std::snprintf(text, sizeof text, "H %08X %d", unsigned(s.id), car.number);
            Send(text);
            Notice(car.Mine() ? std::string(kNames[s.kind]) + ": YOU ARE HIT!" : "HIT!");
            gone = true;
        }
        // The traffic: the PC that fired decides, and tells the others.
        // (A blue one after the leader goes over it.)
        if (!gone && s.mine && s.age >= kSafe && s.kind != kBanana && !(s.kind == kBlue && s.chasing)) {
            // The traffic drives the road's way: each vehicle a box that way, from its box in the world.
            Vec way = s.heading;
            if (s.on_road) TrackWorld(s.road, &way);
            way = Unit(Flat(way));
            for (const Civil& civil : traffic) {
                if (Length(Flat(civil.middle - s.place)) > civil.reach + 40.0f ||
                    std::fabs(civil.middle.y - 0.5f * (before.y + s.place.y)) > kCivilHeight)
                    continue;
                const float half_long = civil.half.x * std::fabs(way.x) + civil.half.z * std::fabs(way.z);
                const float half_wide =
                    std::min(kCivilWide, civil.half.x * std::fabs(way.z) + civil.half.z * std::fabs(way.x));
                if (!Through(before, s.place, civil.middle, way, half_long + kShell, half_wide + kShell)) continue;
                // Thrown on the shot's way, and up.
                const Vec push = Flat(s.heading) * std::clamp(s.speed * 0.35f, 12.0f, 32.0f) + Vec{0, 13.0f, 0};
                if (!Wreck(c, civil, push)) continue;
                if (kLog)
                    std::fprintf(stderr, "[mk] %s %08X hits the traffic at (%.1f %.1f %.1f)\n", kNames[s.kind], unsigned(s.id),
                                 civil.middle.x, civil.middle.y, civil.middle.z);
                char text[160];
                std::snprintf(text, sizeof text, "T %08X %.1f %.1f %.1f %.1f %.1f %.1f", unsigned(s.id), civil.middle.x,
                              civil.middle.y, civil.middle.z, push.x, push.y, push.z);
                Send(text);
                g_bursts.push_back({civil.middle});
                Notice("HIT!");
                gone = true;
                break;
            }
        }
        if (gone) {
            if (kLog && s.mine)
                std::fprintf(stderr, "[mk] %s %08X gone after %.1f s, %d bounces\n", kNames[s.kind], unsigned(s.id), s.age,
                             s.bounces);
            g_shots.erase(g_shots.begin() + i);
        } else {
            ++i;
        }
    }
    if (incoming && g_notice_left <= 0.0f) Notice("INCOMING!", 0.3f);
    // What this PC's player hears: each shell in flight, and each hit as it happens.
    static std::vector<Sound> heard;
    heard.clear();
    for (Shot& s : g_shots) {
        Sound sound;
        if (s.kind == kBanana || !Hear(s.place, &sound.distance, &sound.pan)) continue;
        sound.id = s.id;
        sound.closing = s.heard >= 0 && seconds > 0 ? std::clamp((s.heard - sound.distance) / seconds, -120.0f, 120.0f) : 0.0f;
        s.heard = sound.distance;
        heard.push_back(sound);
    }
    Sounds(heard);
    for (const Burst& b : g_bursts) {
        float distance = 0, pan = 0;
        if (b.age == 0.0f && Hear(b.place, &distance, &pan)) SoundHit(distance, pan);
    }
    for (std::size_t i = 0; i < g_bursts.size();) {
        g_bursts[i].age += seconds;
        if (g_bursts[i].age > kBurst) g_bursts.erase(g_bursts.begin() + i);
        else ++i;
    }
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
    const Mode mode = ModeNow();
    const bool on = mode != kOff;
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
        if (!on || generated::ReadU32(kCarCount) == 0) {
            g_shots.clear();
            g_thrown.clear();
            g_taken.clear();
            g_bursts.clear();
            g_boxes.clear();
            g_item = -1;
            if (g_race_from) {
                g_race_from = 0;
                for (Scripted& s : Script())
                    if (s.from_race) s.done = false;
            }
        }
        Sounds({});     // (nothing heard while the race waits)
        Badge("");
        return;
    }
    if (!g_race_from) {
        g_race_from = frame;
        g_item = -1;
        g_boxes.clear();
        if (kLog) std::fprintf(stderr, "[mk] a race, from frame %llu\n", static_cast<unsigned long long>(frame));
    }
    // The road (read once it is there), and the boxes on it.
    const bool road = TrackRead();
    if (road && g_boxes.empty()) PlaceBoxes();
    g_me = me->place;
    g_clock += seconds;
    for (const std::string& line : lines) Take(line);

    // The boxes: back after a while; this car through one takes a shot.
    for (std::size_t i = 0; i < g_boxes.size(); ++i) {
        Box& b = g_boxes[i];
        if (b.hidden > 0) {
            b.hidden -= seconds;
            continue;
        }
        if (g_item >= 0 || me->Crashing()) continue;
        if (Length(Flat(b.place - me->place)) > kBoxReach || std::fabs(b.place.y - me->place.y) > 3.5f) continue;
        b.hidden = kBoxBack;
        const int got = Roll(me->rank, int(cars.size()));
        Send("B " + std::to_string(i));
        if (kLog)
            std::fprintf(stderr, "[mk] box %zu: %s (rank %d of %zu)\n", i, got == kBoostItem ? "BOOST" : kNames[got], me->rank,
                         cars.size());
        if (got == kBoostItem) {
            // Not held: the boost bar filled.
            WriteF32(me->car + kCarBoost, F32(me->car + kCarBoostSize));
            Notice("BOOST!", 1.5f);
        } else {
            g_item = got;
        }
    }

    static bool fire_was = false;
    bool fire = ControlsHeld(bindings::kR3);
    for (Scripted& s : Script()) {
        if (s.done || frame < s.frame + (s.from_race ? g_race_from : 0)) continue;
        s.done = true;
        std::fprintf(stderr, "[mk] frame %llu: %s\n", static_cast<unsigned long long>(frame), s.what.c_str());
        if (s.what == "green") Fire(cars, *me, kGreen, false);
        else if (s.what == "back") Fire(cars, *me, kGreen, true);
        else if (s.what == "side") {
            // (a green one half a turn to the side: its bounces)
            Car turned = *me;
            const Vec at = Unit(Flat(me->at));
            turned.at = Vec{at.x * 0.7071f - at.z * 0.7071f, 0, at.x * 0.7071f + at.z * 0.7071f};
            Fire(cars, turned, kGreen, false);
        }
        else if (s.what == "red") Fire(cars, *me, kRed, false);
        else if (s.what == "blue") Fire(cars, *me, kBlue, false);
        else if (s.what == "hold_green") g_item = kGreen;
        else if (s.what == "hold_red") g_item = kRed;
        else if (s.what == "hold_blue") g_item = kBlue;
        else if (s.what == "hold_banana") g_item = kBanana;
        else if (s.what == "banana") Fire(cars, *me, kBanana, false);
        else if (s.what == "banana_back") Fire(cars, *me, kBanana, true);
        else if (s.what == "red_back") Fire(cars, *me, kRed, true);
        else if (s.what == "roll") {
            // (what the boxes give at each rank, of 1000)
            const int n = int(cars.size());
            for (int rank = 1; rank <= n; ++rank) {
                int got[kKinds + 1] = {};
                for (int k = 0; k < 1000; ++k) ++got[Roll(rank, n)];
                std::fprintf(stderr, "[mk]   rank %d of %d: green %d, red %d, blue %d, banana %d, boost %d\n", rank, n, got[0],
                             got[1], got[2], got[3], got[4]);
            }
        }
        else if (s.what == "fire") { fire = true; fire_was = false; }
        else if (s.what == "lights") mk::LogLights(40);
        else if (s.what == "self") Crash(c, *me);
        else if (s.what == "boost") WriteF32(me->car + kCarBoost, F32(me->car + kCarBoostSize));
        else if (s.what == "empty") WriteF32(me->car + kCarBoost, 0.0f);
        else if (s.what == "road") {
            float off = 0;
            const RoadPlace at = TrackLocate(me->place, -1, &off);
            float half = 0;
            TrackWorld(at, nullptr, nullptr, &half);
            std::fprintf(stderr, "[mk]   the road: %d sections; this car at section %.1f, %.1f m across (the road %.1f m wide), %.1f m off it; %zu boxes, item %d\n",
                         TrackSections(), at.along, at.across, 2 * half, off, g_boxes.size(), g_item);
        } else if (s.what == "cars") {
            for (const Car& car : cars)
                std::fprintf(stderr, "[mk]   car 0x%08X vehicle 0x%08X class 0x%08X number %d rank %d at (%.1f %.1f %.1f) boost %.0f/%.0f\n",
                             unsigned(car.car), unsigned(car.vehicle), unsigned(car.kind),
                             int(s8(generated::ReadU8(car.car + kCarNumber))), car.rank, car.place.x, car.place.y,
                             car.place.z, F32(car.car + kCarBoost), F32(car.car + kCarBoostSize));
        }
    }
    if (fire && !fire_was && !me->Crashing()) {
        const bool back = ControlsThrowBack();
        if (g_item >= 0) {
            Fire(cars, *me, g_item, back);
            g_item = -1;
        } else {
            Notice("NO ITEM", 1.0f);
        }
    }
    fire_was = fire;
    Step(c, cars, seconds);

    if (g_notice_left > 0.0f) g_notice_left -= seconds;
    const std::string state = std::string("MK ULTRA: ") + (g_item >= 0 ? kNames[g_item] : "NO ITEM");
    Badge(g_notice_left > 0.0f ? g_notice : state);
}

/* The race's view about to be fogged (graphics.cpp, before 0x002419C0): the
   shots and the boxes drawn in it (mk_draw.cpp). */
void MkUltraScene(lifted::Context& c) {
    static const char* const mark = std::getenv("B3_MK_MARK");
    // (its value: how far above the car's middle - 0, inside it, tests the depth)
    static const float mark_lift = mark ? std::strtof(mark, nullptr) : 0.0f;
    static const bool edges = std::getenv("B3_MK_ROAD") != nullptr;
    static std::vector<Thing> things;
    things.clear();
    if (ModeNow() != kOff && g_race_from) {
        for (const Shot& s : g_shots) {
            Thing t;
            t.model = kModelOf[s.kind];
            t.place = s.place;
            t.size = kBig;
            // (a shell spins; a banana tumbles through the air, then lies still)
            t.turn = s.kind != kBanana ? s.age * 9.0f : s.Lying() ? float(s.id & 7u) : s.age * 12.0f;
            things.push_back(t);
        }
        for (const Burst& b : g_bursts) {
            // (a ball of light that grows and goes out, a brighter one inside it)
            const float t = b.age / kBurst;
            for (int k = 0; k < 2; ++k) {
                Thing burst;
                burst.model = kModelBurst;
                burst.place = b.place + Vec{0, 0.8f, 0};
                burst.size = (k ? 0.6f : 1.0f) * (1.5f + 6.0f * t);
                burst.fade = (1.0f - t) * (1.0f - t);
                things.push_back(burst);
            }
        }
        // The item held, over this PC's car.
        if (g_item >= 0)
            for (const Car& car : Cars())
                if (car.Mine()) {
                    Thing held;
                    held.model = kModelOf[g_item];
                    held.place = car.place + Vec{0, 1.9f, 0};
                    held.turn = float(g_clock) * 2.5f;
                    held.size = 0.6f;
                    things.push_back(held);
                }
        for (const Box& b : g_boxes) {
            if (b.hidden > 0 || Length(b.place - g_me) > 350.0f) continue;
            Thing t;
            t.model = kModelBox;
            // (each at its own turn, bobbing a little)
            const float own = float(&b - g_boxes.data());
            t.place = b.place + Vec{0, 0.12f * std::sin(float(g_clock) * 2.0f + own), 0};
            t.turn = float(g_clock) * 1.3f + own;
            t.tilt = 0.6f;
            things.push_back(t);
        }
        if (mark)
            for (const Car& car : Cars()) {
                Thing t;
                t.model = car.Mine() ? kModelGreen : kModelRed;
                t.place = car.place + Vec{0, mark_lift, 0};
                t.turn = float(g_clock) * 2.0f;
                things.push_back(t);
            }
        // B3_MK_ROAD=1: a shell on each edge of the road, the sections about this car (the road's test).
        if (edges && TrackSections()) {
            const RoadPlace at = TrackLocate(g_me, -1);
            for (int k = -4; k < 40; ++k) {
                float half = 0;
                TrackWorld({at.along + float(k), 0}, nullptr, nullptr, &half);
                for (int side = -1; side <= 1; side += 2) {
                    Thing t;
                    t.model = side < 0 ? kModelGreen : kModelRed;
                    t.place = TrackWorld({TrackWrap(float(int(at.along)) + float(k)), half * float(side)});
                    things.push_back(t);
                }
            }
        }
    }
    Draw(c, things, float(g_clock));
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
