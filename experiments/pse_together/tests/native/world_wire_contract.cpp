// Pure wire-codec contract for world_sync.hpp (lasers, movers, scripts, distinct event/request opcodes).
#include "world_sync.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <set>

using namespace pse::world;

namespace {
unsigned checks{}, failures{};
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", what); }
}

void laserCodec() {
    bool active = false;
    float timer = -1.0f;

    // Active beam with zero timer
    unpackLaser(packLaser(true, 0.0f), active, timer);
    check(active && timer == 0.0f, "packLaser(true, 0) round-trips exactly");

    // Timed off beam at full 300.0f (10 seconds at 0.5/tick)
    unpackLaser(packLaser(false, 300.0f), active, timer);
    check(!active && std::fabs(timer - 300.0f) < 0.05f, "packLaser(false, 300.0f) round-trips within 0.1");

    // Fractional timer rounding (tenths precision)
    unpackLaser(packLaser(false, 12.34f), active, timer);
    check(!active && std::fabs(timer - 12.3f) < 0.05f, "packLaser rounds tenths cleanly");
    unpackLaser(packLaser(false, 12.36f), active, timer);
    check(!active && std::fabs(timer - 12.4f) < 0.05f, "packLaser rounds half-up cleanly");

    // Negative / NaN / +/-Inf / overflow boundary values
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    unpackLaser(packLaser(false, -50.0f), active, timer);
    check(!active && timer == 0.0f, "negative timer clamps to 0");
    unpackLaser(packLaser(true, nan), active, timer);
    check(active && timer == 0.0f, "NaN timer clamps to 0 without losing active bit");
    unpackLaser(packLaser(false, -inf), active, timer);
    check(!active && timer == 0.0f, "-Inf timer clamps to 0");
    unpackLaser(packLaser(false, inf), active, timer);
    check(!active && std::fabs(timer - 6553.5f) < 0.05f, "+Inf timer clamps to max 6553.5");
    unpackLaser(packLaser(true, 99999.0f), active, timer);
    check(active && std::fabs(timer - 6553.5f) < 0.05f, "huge timer clamps to max 6553.5 with active bit intact");
}

void moverAndScriptCodec() {
    // Reversible timed door (type 2) with and without reopen bit
    for (bool reopen : {false, true}) {
        const Mover in{0, 2, 359, reopen};
        const Mover out = moverFromWire(moverToWire(in), static_cast<std::uint32_t>(in.sector));
        check(out.cls == in.cls && out.type == in.type && out.sector == in.sector && out.reopen == in.reopen,
            "moverToWire/moverFromWire preserves class, type, sector, and reopen bit");
    }
    // Floor plate (class 3, type 23) and toggle floor (type 25) wire encoding
    for (std::uint8_t floorType : {static_cast<std::uint8_t>(23), static_cast<std::uint8_t>(25)}) {
        const Mover in{3, floorType, 142, false};
        const Mover out = moverFromWire(moverToWire(in), static_cast<std::uint32_t>(in.sector));
        check(out.cls == 3 && out.type == floorType && out.sector == 142 && !out.reopen,
            "floor plate / toggle floor Mover wire round-trip");
    }
    // Platform kind 4 (kexSlaveMoverFloor state 0..3) and kind 3 (laser) values
    {
        const Platform pFloor{142, 4, 3};
        check(pFloor.sector == 142 && pFloor.kind == 4 && pFloor.value == 3, "Platform kind 4 carries floor mover state");
        const Platform pLaser{57, 3, packLaser(false, 299.5f)};
        bool a = true; float t = 0.0f;
        unpackLaser(pLaser.value, a, t);
        check(pLaser.sector == 57 && pLaser.kind == 3 && !a && std::fabs(t - 299.5f) < 0.05f,
            "Platform kind 3 carries packed laser state and timer");
    }
    const auto sc = unpackScript(7, packXY(-1234.0f, 5678.0f), packZ(-320.0f));
    check(sc.num == 7 && sc.pos && sc.x == -1234.0f && sc.y == 5678.0f && sc.z == -320.0f,
        "packXY/packZ/unpackScript round-trips signed world coordinates");

    // Chronological SwitchOp default and explicit states (switch press vs tag reset)
    {
        const SwitchOp defOp{};
        check(!defOp.reset && defOp.face == -1 && defOp.evOrTag == -1, "SwitchOp default-initializes safely");
        const SwitchOp pressOp{false, 2685, 0};
        const SwitchOp resetOp{true, -1, 15};
        check(!pressOp.reset && pressOp.face == 2685 && pressOp.evOrTag == 0, "SwitchOp press carries face and event");
        check(resetOp.reset && resetOp.face == -1 && resetOp.evOrTag == 15, "SwitchOp reset carries tag");
    }
}

void opcodeUniqueness() {
    const std::set<std::uint16_t> evs{
        EvMover, EvKeys, EvAchievement, EvScript, EvBreak, EvSound, EvEnemyGone, EvPickup,
        EvSwitch, EvDifficulty, EvEnemyDeath, EvEnemyHurt, EvMapAll, EvItemBack, EvTeamItem,
        EvKills, EvEquip, EvSwitchReset, EvLaser
    };
    check(evs.size() == 19, "all Ev* world event opcodes are distinct");

    const std::set<std::uint8_t> reqs{
        ReqMover, ReqAchievement, ReqScript, ReqMap, ReqBreak, ReqSound,
        ReqHit, ReqSelfDamage, ReqTouch, ReqSwitch
    };
    check(reqs.size() == 10, "all Req* interaction request opcodes are distinct");
}

void sectorPlaneDelta() {
    // Flat floor (inward normal nz = +1.0, d = -z): lowering floor from z=+272 (d=-272) to z=+256 (d=-256)
    // must pass deltaZ = -16.0 to MovePlane so d_new = d_old - nz * deltaZ = -272 - (-16) = -256 in ONE step.
    {
        const float dz = planeMoveDelta(-272.0f, -256.0f, 1.0f);
        check(std::fabs(dz - (-16.0f)) < 1e-4f, "flat floor lower: planeMoveDelta(-272, -256, +1) == -16");
        check(std::fabs((-272.0f - 1.0f * dz) - (-256.0f)) < 1e-4f, "flat floor lower converges in one step");
    }
    // SLAVCAMP sec 291 regression: client floor d=-1280 (z=+1280), host floor d=+256 (z=-256).
    // Previous inverted sign passed +1536 and diverged exponentially (-2816 -> -5888 -> ... -> -INF).
    {
        const float dz = planeMoveDelta(-1280.0f, 256.0f, 1.0f);
        check(std::fabs(dz - (-1536.0f)) < 1e-4f, "SLAVCAMP sec 291 floor lower: deltaZ == -1536");
        check(std::fabs((-1280.0f - 1.0f * dz) - 256.0f) < 1e-4f, "SLAVCAMP sec 291 floor converges in one step");
    }
    // Flat floor raise: z=-256 (d=+256) to z=+128 (d=-128) -> deltaZ = +384.
    {
        const float dz = planeMoveDelta(256.0f, -128.0f, 1.0f);
        check(std::fabs(dz - 384.0f) < 1e-4f, "flat floor raise: deltaZ == +384");
        check(std::fabs((256.0f - 1.0f * dz) - (-128.0f)) < 1e-4f, "flat floor raise converges in one step");
    }
    // Flat ceiling (inward normal nz = -1.0, d = +z): opening door from z=128 (d=128) to z=256 (d=256) -> deltaZ = +128.
    {
        const float dz = planeMoveDelta(128.0f, 256.0f, -1.0f);
        check(std::fabs(dz - 128.0f) < 1e-4f, "flat ceiling raise: planeMoveDelta(128, 256, -1) == +128");
        check(std::fabs((128.0f - (-1.0f) * dz) - 256.0f) < 1e-4f, "flat ceiling raise converges in one step");
    }
    // Sloped floor (nz = +0.8) and sloped ceiling (nz = -0.8) converge in one step.
    {
        const float dzf = planeMoveDelta(-100.0f, -84.0f, 0.8f);
        check(std::fabs(dzf - (-20.0f)) < 1e-4f, "sloped floor delta divides by nz");
        check(std::fabs((-100.0f - 0.8f * dzf) - (-84.0f)) < 1e-4f, "sloped floor converges in one step");
        const float dzc = planeMoveDelta(100.0f, 180.0f, -0.8f);
        check(std::fabs(dzc - 100.0f) < 1e-4f, "sloped ceiling delta divides by nz");
        check(std::fabs((100.0f - (-0.8f) * dzc) - 180.0f) < 1e-4f, "sloped ceiling converges in one step");
    }
    // Deadband, degenerate normal, nonfinite, and extreme out-of-range guards return 0.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    check(planeMoveDelta(-256.0f, -255.6f, 1.0f) == 0.0f, "planeMoveDelta deadband <= 0.5 returns 0");
    check(planeMoveDelta(-256.0f, -200.0f, 0.0f) == 0.0f, "planeMoveDelta rejects vertical normal nz == 0");
    check(planeMoveDelta(-256.0f, -200.0f, 0.05f) == 0.0f, "planeMoveDelta rejects near-vertical normal |nz| < 0.1");
    check(planeMoveDelta(nan, -200.0f, 1.0f) == 0.0f, "planeMoveDelta rejects NaN curD");
    check(planeMoveDelta(-256.0f, inf, 1.0f) == 0.0f, "planeMoveDelta rejects Inf targetD");
    check(planeMoveDelta(-256.0f, -200.0f, nan) == 0.0f, "planeMoveDelta rejects NaN nz");
    check(planeMoveDelta(0.0f, -50000.0f, 1.0f) == 0.0f, "planeMoveDelta rejects extreme > 16384 jump");
}
} // namespace

int main() {
    laserCodec();
    moverAndScriptCodec();
    opcodeUniqueness();
    sectorPlaneDelta();
    std::printf("world_wire_contract: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
