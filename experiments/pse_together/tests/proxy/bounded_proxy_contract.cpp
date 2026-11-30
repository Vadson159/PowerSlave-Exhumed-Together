// Portable S0.4 numeric/lifetime contract. No KEX, Frida, DLL load, thread witness or native proof.
#include "bounded_proxy.hpp"

#include <bit>
#include <cstdio>
#include <limits>
#include <span>
#include <type_traits>
#include <vector>

using namespace pse::bounded;

namespace {
unsigned checks{}, failures{};
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", what); }
}
constexpr std::uintptr_t Actor = 0x1000, Node = 0x2000;
Lifetime live() {
    Lifetime l;
    check(l.beginSpawn() && l.acceptSpawn(Actor, Node), "fixture creates one logical live Actor");
    return l;
}
Lifetime retiring() {
    auto l = live();
    check(l.beginRemove() && l.poolReturn(Actor, true), "fixture consumes Remove then matching controlled PoolReturn");
    return l;
}
void geometry() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    check(finite({0.0f, -0.0f, 1.0f}), "finite accepts ordinary float32 values");
    for (unsigned axis = 0; axis != 3; ++axis) {
        Vec3 p{}; p[axis] = nan;
        check(!finite(p), "finite rejects NaN on each axis");
        p[axis] = inf;
        check(!finite(p), "finite rejects +Infinity on each axis");
        p[axis] = -inf;
        check(!finite(p), "finite rejects -Infinity on each axis");
    }
    const std::array<Plane, 6> box{{
        {1.0, 0.0, 0.0, 12.0}, {-1.0, 0.0, 0.0, 12.0},
        {0.0, 1.0, 0.0, 12.0}, {0.0, -1.0, 0.0, 12.0},
        {0.0, 0.0, 1.0, 24.0}, {0.0, 0.0, -1.0, 24.0}
    }};
    check(inside(box, {12.0f, -12.0f, 24.0f}), "inside includes exact plane equality");
    check(!inside(box, {12.0001f, 0.0f, 0.0f}), "inside rejects just beyond a face");
    check(!inside(box, {0.0f, nan, 0.0f}), "inside rejects nonfinite point");
    check(fits(box, {0.0f, 0.0f, 0.0f}), "AABB fits all six touching faces");
    check(!fits(box, {0.0001f, 0.0f, 0.0f}), "AABB rejects center-inside box with a leaking corner");
    check(!fits(box, {0.0f, 0.0f, nan}), "AABB rejects nonfinite origin");
    for (unsigned mask = 0; mask != 8; ++mask) {
        // A different oblique plane excludes exactly one of the eight AABB corners each time.
        const std::array<Plane, 1> slant{{{
            (mask & 1u) ? 1.0 : -1.0,
            (mask & 2u) ? 1.0 : -1.0,
            (mask & 4u) ? 1.0 : -1.0, 47.0
        }}};
        check(inside(slant, {0.0f, 0.0f, 0.0f}) && !fits(slant, {0.0f, 0.0f, 0.0f}),
            "all eight signed corner combinations are required");
    }
    // At 2^28 the float32 spacing exceeds the AABB half-width: float-rounded corners would lie
    // on this face and wrongly pass, while the JS/double corner extends past it by 12.
    const std::array<Plane, 1> tight{{{-1.0, 0.0, 0.0, 268435456.0}}};
    check(inside(tight, {268435456.0f, 0.0f, 0.0f}) && !fits(tight, {268435456.0f, 0.0f, 0.0f}),
        "AABB corner sums retain JS double precision");
    for (unsigned coefficient = 0; coefficient != 4; ++coefficient) {
        std::array<Plane, 1> bad{{{1.0, 0.0, 0.0, 12.0}}};
        bad[0][coefficient] = std::numeric_limits<double>::quiet_NaN();
        check(!inside(bad, {}) && !fits(bad, {}), "NaN plane data never attests bounds");
        bad[0][coefficient] = std::numeric_limits<double>::infinity();
        check(!inside(bad, {}) && !fits(bad, {}), "infinite plane data never attests bounds");
    }
    check(!teleport({}, {132.0f, 0.0f, 0.0f}), "accepted 132-unit native_step stays a step");
    check(!teleport({}, {160.0f, 0.0f, 0.0f}), "exactly 160 units remains native_step");
    check(!teleport({}, {96.0f, 128.0f, 0.0f}), "3D distance, not component maximum, includes exactly 160");
    check(teleport({}, {160.00002f, 0.0f, 0.0f}), "float32 value just beyond 160 teleports");
    check(teleport({}, {100.0f, 100.0f, 100.0f}), "diagonal 3D distance beyond 160 teleports");
    check(teleport({-std::numeric_limits<float>::max(), 0.0f, 0.0f},
                   {std::numeric_limits<float>::max(), 0.0f, 0.0f}), "distance subtraction is widened before overflow");
    check(teleport({}, {nan, 0.0f, 0.0f}) && teleport({inf, 0.0f, 0.0f}, {}),
        "invalid distance never selects native_step");
}
std::vector<Plane> boxSector(double x0, double x1, double y0, double y1, double z0, double z1) {
    // Inward-facing planes: n.p + d >= 0 iff x in [x0,x1], y in [y0,y1], z in [z0,z1].
    return {
        { 1.0,  0.0,  0.0, -x0}, {-1.0,  0.0,  0.0,  x1},
        { 0.0,  1.0,  0.0, -y0}, { 0.0, -1.0,  0.0,  y1},
        { 0.0,  0.0,  1.0, -z0}, { 0.0,  0.0, -1.0,  z1}
    };
}
void bodySectorSelection() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    // minPlaneMargin exact boundary behavior
    const auto room = boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 64.0);
    check(minPlaneMargin(room, {50.0f, 50.0f, 32.0f}) == 32.0, "minPlaneMargin returns positive distance to nearest face");
    check(minPlaneMargin(room, {0.0f, 50.0f, 32.0f}) == 0.0, "minPlaneMargin returns 0 on face");
    check(minPlaneMargin(room, {-2.0f, 50.0f, 32.0f}) == -2.0, "minPlaneMargin returns negative margin outside face");
    check(!std::isfinite(minPlaneMargin(std::span<const Plane>{}, {0.0f, 0.0f, 0.0f})), "minPlaneMargin rejects empty plane list");
    check(!std::isfinite(minPlaneMargin(room, {nan, 0.0f, 0.0f})), "minPlaneMargin rejects NaN point");
    check(!std::isfinite(minPlaneMargin(room, {inf, 0.0f, 0.0f})), "minPlaneMargin rejects Inf point");

    // Low ceiling (< 88 units above feet): old z+88 exited ceiling into void; selectBodySector must stay inside.
    {
        const std::vector<std::vector<Plane>> secs{boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 64.0)};
        auto get = [&](std::size_t i) -> std::span<const Plane> { return secs[i]; };
        Vec3 probe{};
        const int chosen = selectBodySector(secs.size(), get, {50.0f, 50.0f, 0.0f}, -1, probe);
        check(chosen == 0 && probe[2] == 4.0f, "low ceiling (<88): feet at floor selects room at body lift +4");
        check(!inside(secs[0], {50.0f, 50.0f, 88.0f}), "regression guard: old z+88 anchor was outside low ceiling");
    }

    // Room-over-room: lower [0..80], upper [80..200].
    {
        const std::vector<std::vector<Plane>> secs{
            boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 80.0),
            boxSector(0.0, 100.0, 0.0, 100.0, 80.0, 200.0)
        };
        auto get = [&](std::size_t i) -> std::span<const Plane> { return secs[i]; };
        Vec3 probe{};
        // Feet on lower floor (z=0): old z+88=88 wrongly placed proxy into upper sector 1!
        int chosen = selectBodySector(secs.size(), get, {50.0f, 50.0f, 0.0f}, -1, probe);
        check(chosen == 0 && probe[2] == 4.0f, "room-over-room: feet on lower floor stays in lower sector 0");
        // Feet on upper floor (z=80): probe at z+4=84 is strictly in upper sector 1.
        chosen = selectBodySector(secs.size(), get, {50.0f, 50.0f, 80.0f}, 0, probe);
        check(chosen == 1 && probe[2] == 84.0f, "room-over-room: feet on upper floor moves to upper sector 1");
        // Jumping near lower ceiling (feet at z=78, only 2 units below ceiling): must NOT jump into upper sector 1!
        chosen = selectBodySector(secs.size(), get, {50.0f, 50.0f, 78.0f}, 0, probe);
        check(chosen == 0 && probe[2] == 78.0f, "room-over-room: jumping near lower ceiling stays in lower sector 0");
    }

    // Underwater below dry sector: water [-128..0], dry [0..128].
    {
        const std::vector<std::vector<Plane>> secs{
            boxSector(0.0, 100.0, 0.0, 100.0, -128.0, 0.0),
            boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 128.0)
        };
        auto get = [&](std::size_t i) -> std::span<const Plane> { return secs[i]; };
        Vec3 probe{};
        // Swimming near water surface (z=-20 and z=-2): old z+88=+68 wrongly put proxy in dry sector 1.
        int chosen = selectBodySector(secs.size(), get, {50.0f, 50.0f, -20.0f}, 0, probe);
        check(chosen == 0 && probe[2] == -20.0f, "underwater stays in water sector 0");
        chosen = selectBodySector(secs.size(), get, {50.0f, 50.0f, -2.0f}, 0, probe);
        check(chosen == 0 && probe[2] == -2.0f, "swimming right under water surface stays in water sector 0");
        // Emerged onto dry ledge (z=0): moves cleanly to dry sector 1.
        chosen = selectBodySector(secs.size(), get, {50.0f, 50.0f, 0.0f}, 0, probe);
        check(chosen == 1 && probe[2] == 4.0f, "standing on dry surface moves to dry sector 1");
    }

    // Shared vertical portal boundary (x=100 between sector 0 [0..100] and sector 1 [100..200]).
    {
        const std::vector<std::vector<Plane>> secs{
            boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 128.0),
            boxSector(100.0, 200.0, 0.0, 100.0, 0.0, 128.0)
        };
        auto get = [&](std::size_t i) -> std::span<const Plane> { return secs[i]; };
        Vec3 probe{};
        check(selectBodySector(secs.size(), get, {100.0f, 50.0f, 0.0f}, 0, probe) == 0,
            "shared portal tie prefers currentSector 0");
        check(selectBodySector(secs.size(), get, {100.0f, 50.0f, 0.0f}, 1, probe) == 1,
            "shared portal tie prefers currentSector 1");
        const int fresh = selectBodySector(secs.size(), get, {100.0f, 50.0f, 0.0f}, -1, probe);
        check(fresh == 0 || fresh == 1, "shared portal tie without currentSector picks valid sector");
    }

    // Wall contact fallback (-2 and -16 margins) and out-of-bounds rejection.
    {
        const std::vector<std::vector<Plane>> secs{boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 128.0)};
        auto get = [&](std::size_t i) -> std::span<const Plane> { return secs[i]; };
        Vec3 probe{};
        check(selectBodySector(secs.size(), get, {-1.5f, 50.0f, 0.0f}, 0, probe) == 0,
            "wall contact within 2 units falls back to adjacent sector");
        check(selectBodySector(secs.size(), get, {-12.0f, 50.0f, 0.0f}, 0, probe) == 0,
            "wall contact within 16 units (player radius) falls back to adjacent sector");
        check(selectBodySector(secs.size(), get, {-25.0f, 50.0f, 0.0f}, 0, probe) == -1,
            "point far outside all sectors returns -1");
        check(selectBodySector(secs.size(), get, {nan, 50.0f, 0.0f}, 0, probe) == -1,
            "nonfinite feet returns -1");
        check(selectBodySector(0, get, {50.0f, 50.0f, 0.0f}, -1, probe) == -1,
            "empty sector set returns -1");
    }

    // Sloped upper-story ROR bridge over lower sector: cylinder/playout dip below sloped floor must NOT drop proxy into lower room,
    // while actually falling well below the bridge or diving into flat water still transitions immediately.
    {
        // Sloped plane z = 100 + 0.3*(x - 50), unit normal n = (-0.3, 0, 1) / sqrt(1.09).
        const double inv = 1.0 / std::sqrt(1.09);
        const double nx = -0.3 * inv, nz = 1.0 * inv;
        // At x=50, z=100: nx*50 + nz*100 + d = 0 => d = -(nx*50 + nz*100).
        const double dUp = -(nx * 50.0 + nz * 100.0);
        const std::vector<Plane> lower{
            {1.0, 0.0, 0.0, 0.0}, {-1.0, 0.0, 0.0, 100.0},
            {0.0, 1.0, 0.0, 0.0}, {0.0, -1.0, 0.0, 100.0},
            {0.0, 0.0, 1.0, 0.0},
            {-nx, 0.0, -nz, -dUp} // sloped ceiling matching upper floor
        };
        const std::vector<Plane> upper{
            {1.0, 0.0, 0.0, 0.0}, {-1.0, 0.0, 0.0, 100.0},
            {0.0, 1.0, 0.0, 0.0}, {0.0, -1.0, 0.0, 100.0},
            {nx, 0.0, nz, dUp},   // sloped floor
            {0.0, 0.0, -1.0, 240.0}
        };
        const std::vector<std::vector<Plane>> secs{lower, upper};
        auto get = [&](std::size_t i) -> std::span<const Plane> { return secs[i]; };
        Vec3 probe{};
        const auto sm = splitPlaneMargin(upper, {50.0f, 50.0f, 97.0f});
        check(sm.hasWall && sm.hasVert && sm.slopedFloor && sm.wall == 50.0 && sm.vert < 0.0 && sm.vert > -4.0,
            "splitPlaneMargin detects sloped floor and separates wall/vertical margins");
        // Feet dipped 3 units below sloped upper floor (strictly inside lower sector 0 at feet): must stay in upper sector 1!
        check(selectBodySector(secs.size(), get, {50.0f, 50.0f, 97.0f}, 1, probe) == 1 && probe[2] > 100.0f,
            "sloped ROR bridge: minor dip below sloped floor keeps upper sector 1");
        // Feet dropped 20 units below bridge: transitions cleanly to lower sector 0.
        check(selectBodySector(secs.size(), get, {50.0f, 50.0f, 80.0f}, 1, probe) == 0 && probe[2] == 80.0f,
            "sloped ROR bridge: real fall below bridge transitions to lower sector 0");
        // Flat water regression guard: dipping 2 units below flat dry floor (currentSector=1) switches to water (0) immediately.
        const std::vector<std::vector<Plane>> waterSecs{
            boxSector(0.0, 100.0, 0.0, 100.0, -128.0, 0.0),
            boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 128.0)
        };
        auto getW = [&](std::size_t i) -> std::span<const Plane> { return waterSecs[i]; };
        check(selectBodySector(waterSecs.size(), getW, {50.0f, 50.0f, -2.0f}, 1, probe, [](int cand) { return cand == 0; }) == 0,
            "flat water surface: stepping down from dry sector 1 immediately enters adjacent water sector 0");
        // Sub-unit float slop (-0.01) on a flat upper-story ROR floor must NOT drop the proxy into the lower room beneath.
        check(selectBodySector(waterSecs.size(), getW, {50.0f, 50.0f, -0.01f}, 1, probe) == 1 && probe[2] > 0.0f,
            "flat ROR upper floor: sub-unit float slop stays in upper sector 1");
        check(selectBodySector(waterSecs.size(), getW, {50.0f, 50.0f, -0.01f}, -1, probe) == 1 && probe[2] > 0.0f,
            "flat ROR upper floor: sub-unit float slop without currentSector resolves to upper sector 1");
    }

    // Stepping up from an adjacent hallway onto a raised ROR upper floor/bridge (16-unit step) during 160 ms playout lerp:
    // sector 0 = hallway [x: -100..0, z: 112..240] (adjoins upper bridge 2, NOT lower canal 1),
    // sector 1 = lower canal [x: 0..100, z: 0..128],
    // sector 2 = upper ROR bridge [x: 0..100, z: 128..256].
    {
        const std::vector<std::vector<Plane>> rorStep{
            boxSector(-100.0, 0.0, 0.0, 100.0, 112.0, 240.0),
            boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 128.0),
            boxSector(0.0, 100.0, 0.0, 100.0, 128.0, 256.0)
        };
        auto getR = [&](std::size_t i) -> std::span<const Plane> { return rorStep[i]; };
        auto adjFromHall = [](int cand) noexcept { return cand == 2; };
        Vec3 probe{};
        // Lerped midpoint (x=20, z=120): horizontally over bridge/canal, vertically 8 units below bridge floor (strictly in canal 1).
        // Because hallway 0 connects to upper bridge 2 (not canal 1) and feet+16 is inside bridge 2, proxy must enter bridge 2.
        check(selectBodySector(rorStep.size(), getR, {20.0f, 50.0f, 120.0f}, 0, probe, adjFromHall) == 2 && probe[2] > 128.0f,
            "step-up ROR playout chord enters adjacent upper bridge 2 instead of disconnected lower canal 1");
        // Dropping far below bridge (z=90, >24u below bridge floor) still enters lower canal 1 (e.g. teleporter).
        check(selectBodySector(rorStep.size(), getR, {20.0f, 50.0f, 90.0f}, 0, probe, adjFromHall) == 1 && probe[2] == 90.0f,
            "step-up ROR guard does not block real deep drop (>24 units) into lower sector 1");
    }

    // Moving lift / closing door vertical playout-delay fallback (160ms buffer lag): feet vertically outside by 20..120 units
    // while still inside horizontal wall footprint must resolve instead of failing with P4_SECTOR_AMBIGUOUS.
    {
        const std::vector<std::vector<Plane>> secs{boxSector(0.0, 100.0, 0.0, 100.0, 64.0, 192.0)};
        auto get = [&](std::size_t i) -> std::span<const Plane> { return secs[i]; };
        Vec3 probe{};
        // Lift rose 64 units ahead of delayed pose feet.z = 0: Pass 4 resolves lift sector 0.
        check(selectBodySector(secs.size(), get, {50.0f, 50.0f, 0.0f}, 0, probe) == 0,
            "moving lift: 64-unit vertical lag with currentSector resolves cleanly");
        check(selectBodySector(secs.size(), get, {50.0f, 50.0f, 0.0f}, -1, probe) == 0,
            "moving lift: 64-unit vertical lag without currentSector resolves cleanly");
        // Far vertical gap (> 128 units) still rejected.
        check(selectBodySector(secs.size(), get, {50.0f, 50.0f, -100.0f}, 0, probe) == -1,
            "moving lift: >128-unit vertical gap is rejected");
        // Stacked gap between lower [0..80] and lifted upper [160..280]: feet at z=100 picks closest sector (0) without current,
        // or preserves currentSector (1) when within 128 units.
        const std::vector<std::vector<Plane>> gapSecs{
            boxSector(0.0, 100.0, 0.0, 100.0, 0.0, 80.0),
            boxSector(0.0, 100.0, 0.0, 100.0, 160.0, 280.0)
        };
        auto getG = [&](std::size_t i) -> std::span<const Plane> { return gapSecs[i]; };
        check(selectBodySector(gapSecs.size(), getG, {50.0f, 50.0f, 100.0f}, 1, probe) == 1,
            "moving ROR lift gap prefers currentSector 1 within 128 units");
        check(selectBodySector(gapSecs.size(), getG, {50.0f, 50.0f, 100.0f}, -1, probe) == 0,
            "moving ROR lift gap without currentSector picks vertically nearest sector");
    }
}
void yaw() {
    // Oracle: Float32Array input -> literal net_mapping58b.js normalizeYaw -> Uint32Array bits.
    // Cases include signed zero, float neighbors of +/-pi, large finite input and max float32.
    constexpr std::array<std::array<std::uint32_t, 2>, 18> vectors{{
        {0x00000000u, 0x00000000u}, {0x80000000u, 0x00000000u},
        {0x3e800000u, 0x3e800000u}, {0xc0600000u, 0x40321fb5u},
        {0x40e00000u, 0x3f37812bu}, {0x33d6bf95u, 0x33d6bf95u},
        {0xc0490fdbu, 0x40490fdau}, {0x40490fdbu, 0xc0490fdau},
        {0xc0c90fdbu, 0xb43bbd2eu}, {0x40c90fdbu, 0x343bbd2eu},
        {0xc1c90fdbu, 0xb53bbd2eu}, {0x41c90fdbu, 0x353bbd2eu},
        {0x40490fdau, 0x40490fdau}, {0xc0490fdau, 0xc0490fdau},
        {0x4cbebc20u, 0x3ff8aa3cu}, {0xccbebc20u, 0xbff8aa3cu},
        {0x7f7fffffu, 0xbfc8910au}, {0xff7fffffu, 0x3fc8910au}
    }};
    for (const auto& v : vectors)
        check(std::bit_cast<std::uint32_t>(normalizeYaw(std::bit_cast<float>(v[0]))) == v[1],
            "yaw matches independent JS float32 oracle bits");
    check(std::isnan(normalizeYaw(std::numeric_limits<float>::quiet_NaN())), "yaw NaN stays invalid");
    check(std::isnan(normalizeYaw(std::numeric_limits<float>::infinity())), "yaw infinity stays invalid");
}
void lifetime() {
    static_assert(std::is_same_v<std::underlying_type_t<Phase>, std::uint32_t>);
    static_assert(static_cast<std::uint32_t>(Phase::Waiting) == 0 && static_cast<std::uint32_t>(Phase::Exit) == 7);
    {
        Lifetime l;
        check(l.phase == Phase::Waiting && !l.actor && !l.node && !l.retireNode &&
            !l.spawnAttempted && !l.removeAttempted, "new lifetime starts empty and unattempted");
        check(!l.acceptSpawn(Actor, Node) && !l.beginRemove(), "no accept or Remove before a spawn budget");
        check(l.beginSpawn() && l.spawnAttempted && l.phase == Phase::Spawning, "factory budget consumed before call");
        check(!l.beginSpawn(), "second factory call forbidden while first is in progress");
        check(l.acceptSpawn(Actor, Node), "valid opaque tokens complete the sole spawn");
        check(!l.beginSpawn() && !l.acceptSpawn(Actor + 1, Node + 1) && l.actor == Actor && l.node == Node,
            "live generation cannot be replaced or spawned twice");
        check(l.beginRemove() && l.removeAttempted && l.phase == Phase::Pending, "Remove budget consumed before call");
        check(!l.beginRemove() && l.actor == Actor && l.node == Node, "pending Remove cannot be repeated");
        check(!l.poolReturn(Actor + 1, true) && !l.poolReturn(0, true) && l.actor == Actor && l.node == Node,
            "foreign PoolReturn leaves tracked identity intact");
        check(l.poolReturn(Actor, true) && !l.actor && !l.node && l.retireNode == Node && l.phase == Phase::Retiring,
            "matching controlled PoolReturn invalidates live tokens before trampoline");
        check(!l.poolReturn(Actor, true) && !l.beginRemove() && !l.beginSpawn(),
            "reentrant post-PoolReturn callbacks cannot rediscover Actor or issue native calls");
        check(l.finishRetirement(true, 0, 0, 0) && l.phase == Phase::Retired && !l.retireNode,
            "only complete postconditions retire generation and consume read token");
        check(!l.finishRetirement(true, 0, 0, 0) && !l.beginSpawn() && !l.beginRemove(),
            "retirement is terminal and cannot be used for respawn");
    }
    for (unsigned missing = 0; missing != 2; ++missing) {
        Lifetime l; check(l.beginSpawn(), "failed-factory fixture consumes budget");
        check(!l.acceptSpawn(missing ? Actor : 0, missing ? 0 : Node) && l.phase == Phase::Blocked &&
            !l.actor && !l.node && l.spawnAttempted && !l.beginSpawn(), "null factory/identity result blocks without retry");
    }
    {
        Lifetime l; check(l.beginSpawn(), "exception-factory fixture consumes budget"); l.block();
        check(l.spawnAttempted && !l.beginSpawn() && !l.acceptSpawn(Actor, Node), "factory exception or failed validation never retries");
        l = live(); check(l.beginRemove(), "exception-Remove fixture consumes budget"); l.block();
        check(l.removeAttempted && l.phase == Phase::Blocked && !l.actor && !l.node && !l.retireNode &&
            !l.beginRemove() && !l.beginSpawn(), "indeterminate Remove clears identity and cannot retry");
    }
    {
        auto l = live();
        check(l.poolReturn(Actor, true) && l.phase == Phase::Blocked && !l.actor && !l.node && !l.retireNode,
            "PoolReturn without pending Remove blocks even if caller labels it controlled");
        l = live(); check(l.beginRemove(), "uncontrolled-retirement fixture consumes Remove budget");
        check(l.poolReturn(Actor, false) && l.phase == Phase::Blocked && !l.actor && !l.node && !l.retireNode &&
            !l.finishRetirement(true, 0, 0, 0), "off-sweep or off-thread PoolReturn preserves no read token");
    }
    for (unsigned bad = 0; bad != 5; ++bad) {
        auto l = retiring();
        const bool ok = l.finishRetirement(bad != 0, bad == 1 ? 1 : 0, bad == 2 ? 1 : 0, bad == 3 ? 1 : bad == 4 ? -1 : 0);
        check(!ok && l.phase == Phase::Blocked && !l.actor && !l.node && !l.retireNode,
            "failed retirement postcondition consumes all identity/read tokens");
        check(!l.finishRetirement(true, 0, 0, 0) && !l.beginRemove() && !l.beginSpawn(),
            "failed retirement cannot be retried with later all-zero readings");
    }
    {
        auto l = retiring(); l.block();
        check(l.phase == Phase::Blocked && !l.actor && !l.node && !l.retireNode && l.spawnAttempted && l.removeAttempted,
            "block also invalidates a pending post-PoolReturn read token without resetting budgets");
    }
    for (unsigned state = 0; state != 4; ++state) {
        Lifetime l;
        if (state == 1) check(l.beginSpawn(), "world-exit fixture in factory scope");
        if (state == 2) l = live();
        if (state == 3) l = retiring();
        l.worldExit();
        check(l.phase == Phase::Exit && !l.actor && !l.node && !l.retireNode && !l.beginSpawn() &&
            !l.beginRemove() && !l.acceptSpawn(Actor, Node) && !l.poolReturn(Actor, true) &&
            !l.finishRetirement(true, 0, 0, 0), "worldExit invalidates every token and forbids later calls from every live phase");
    }
}
} // namespace

int main() {
    geometry();
    bodySectorSelection();
    yaw();
    lifetime();
    std::printf("bounded_proxy_contract: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
