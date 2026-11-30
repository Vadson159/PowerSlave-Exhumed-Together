// Pure DOC-58A/58B bounds and one-Actor lifetime bookkeeping for the S0.4 DLL adapter.
// No KEX pointers are dereferenced here. Engine identity, thread/phase/geometry witnesses and every
// native call belong to the caller. These helpers neither establish runtime acceptance nor rearm.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>

namespace pse::bounded {

using Vec3 = std::array<float, 3>;
using Plane = std::array<double, 4>;

inline bool finite(const Vec3& p) noexcept {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

inline bool inside(std::span<const Plane> planes, const Vec3& p) noexcept {
    if (!finite(p)) return false;
    for (const auto& f : planes) {
        for (double v : f) if (!std::isfinite(v)) return false;
        const double margin = f[0] * static_cast<double>(p[0]) + f[1] * static_cast<double>(p[1]) +
            f[2] * static_cast<double>(p[2]) + f[3];
        if (!(margin >= 0.0)) return false;
    }
    return true;
}

// Minimum signed distance from p to any plane of a convex sector (-inf if empty or nonfinite).
inline double minPlaneMargin(std::span<const Plane> planes, const Vec3& p) noexcept {
    constexpr double inf = std::numeric_limits<double>::infinity();
    if (!finite(p) || planes.empty()) return -inf;
    double best = inf;
    for (const auto& f : planes) {
        for (double v : f) if (!std::isfinite(v)) return -inf;
        const double m = f[0] * static_cast<double>(p[0]) + f[1] * static_cast<double>(p[1]) +
            f[2] * static_cast<double>(p[2]) + f[3];
        if (!std::isfinite(m)) return -inf;
        if (m < best) best = m;
    }
    return best;
}

// Separate horizontal wall margin (vertical faces, |n.z| <= 1e-4) and vertical floor/ceiling margin (|n.z| > 1e-4).
struct SplitMargin {
    double wall{-std::numeric_limits<double>::infinity()};
    double vert{-std::numeric_limits<double>::infinity()};
    bool hasWall{};
    bool hasVert{};
    bool slopedFloor{};
};

inline SplitMargin splitPlaneMargin(std::span<const Plane> planes, const Vec3& p) noexcept {
    constexpr double inf = std::numeric_limits<double>::infinity();
    SplitMargin r;
    if (!finite(p) || planes.empty()) return r;
    double w = inf, v = inf;
    for (const auto& f : planes) {
        for (double c : f) if (!std::isfinite(c)) return SplitMargin{};
        const double m = f[0] * static_cast<double>(p[0]) + f[1] * static_cast<double>(p[1]) +
            f[2] * static_cast<double>(p[2]) + f[3];
        if (!std::isfinite(m)) return SplitMargin{};
        if (std::fabs(f[2]) <= 1e-4) {
            r.hasWall = true;
            if (m < w) w = m;
        } else {
            r.hasVert = true;
            if (m < v) v = m;
            if (f[2] > 1e-4 && f[2] < 0.9999) r.slopedFloor = true;
        }
    }
    if (r.hasWall) r.wall = w;
    if (r.hasVert) r.vert = v;
    return r;
}

// Choose the sector containing a player's physical body (feet at `feet`, height ~64), never at the +88 visual sprite anchor.
// `planesOf(index)` returns std::span<const Plane> for sector `index` in [0, count).
// `adjacentToCurrent(index)` returns true if `currentSector` has a portal face adjoining `index`.
// Probes vertical offsets inside the player's body first, breaks shared-boundary ties cleanly (preferring currentSector,
// then deepest interior margin), protects flat/sloped upper-story ROR occupancy against sub-unit float slop and 160 ms
// step-up playout chords, falls back to bounded wall/floor contact tolerance (-16 units), and finally tolerates
// moving-lift/door vertical lag (within 128 units).
template <class PlanesOf, class AdjacentFn>
inline int selectBodySector(std::size_t count, PlanesOf&& planesOf, const Vec3& feet, int currentSector, Vec3& resolvedProbe, AdjacentFn&& adjacentToCurrent) noexcept {
    if (!count || !finite(feet)) return -1;
    const bool haveCurrent = currentSector >= 0 && static_cast<std::size_t>(currentSector) < count;
    // Pass 1: if the player's exact feet position is strictly inside a sector (margin > 0.5, e.g. jumping below a lower-story
    // ceiling or swimming under a water surface), pick that sector immediately so a vertical lift cannot jump across the
    // ceiling/water plane into the story above. Requiring > 0.5 avoids trapping sub-unit float slop (e.g. feet.z = floorZ - 0.001)
    // on a flat upper-story ROR floor into the lower sector beneath.
    {
        int best = -1;
        double bestMargin = 0.0;
        bool currentHit = false;
        for (std::size_t i = 0; i < count; ++i) {
            const double m = minPlaneMargin(planesOf(i), feet);
            if (!(m > 0.5)) continue;
            if (haveCurrent && static_cast<int>(i) == currentSector) currentHit = true;
            if (best < 0 || m > bestMargin) { best = static_cast<int>(i); bestMargin = m; }
        }
        if (best >= 0) {
            if (currentHit) {
                resolvedProbe = feet;
                return currentSector;
            }
            if (haveCurrent) {
                // On a sloped upper-story ROR floor, the player cylinder or 160 ms playout chord can dip slightly below the
                // sloped floor plane into the sector beneath while the body above feet is still strictly inside currentSector.
                const auto curPlanes = planesOf(static_cast<std::size_t>(currentSector));
                const auto curSplit = splitPlaneMargin(curPlanes, feet);
                if (curSplit.slopedFloor && curSplit.hasWall && curSplit.wall >= 0.0 && curSplit.vert >= -16.0) {
                    for (const float dz : {4.0f, 16.0f}) {
                        const Vec3 lifted{feet[0], feet[1], static_cast<float>(static_cast<double>(feet[2]) + dz)};
                        if (minPlaneMargin(curPlanes, lifted) > 0.0) {
                            resolvedProbe = lifted;
                            return currentSector;
                        }
                    }
                }
                // Stepping up from an adjacent hallway onto a raised ROR upper floor/bridge: during the 160 ms playout
                // linear interpolation, (x,y) can enter the upper floor footprint while z is still below its floor plane
                // (inside the disconnected lower sector beneath). Prefer a directly adjacent sector whose walls contain
                // feet and whose interior strictly contains the body within max step height (24 units).
                if (!adjacentToCurrent(best)) {
                    int adjBest = -1;
                    double adjMargin = 0.0;
                    Vec3 adjProbe = feet;
                    for (std::size_t i = 0; i < count; ++i) {
                        if (static_cast<int>(i) == currentSector || !adjacentToCurrent(static_cast<int>(i))) continue;
                        const auto p = planesOf(i);
                        const auto sm = splitPlaneMargin(p, feet);
                        if (!sm.hasWall || !sm.hasVert || !(sm.wall >= 0.0) || !(sm.vert >= -24.0)) continue;
                        for (const float dz : {4.0f, 16.0f, 24.0f}) {
                            const Vec3 lifted{feet[0], feet[1], static_cast<float>(static_cast<double>(feet[2]) + dz)};
                            const double lm = minPlaneMargin(p, lifted);
                            if (lm > 0.0) {
                                if (adjBest < 0 || lm > adjMargin) {
                                    adjBest = static_cast<int>(i);
                                    adjMargin = lm;
                                    adjProbe = lifted;
                                }
                                break;
                            }
                        }
                    }
                    if (adjBest >= 0) {
                        resolvedProbe = adjProbe;
                        return adjBest;
                    }
                }
            }
            resolvedProbe = feet;
            return best;
        }
    }
    // Pass 2: feet lie on a floor/portal plane (margin == 0) or slightly below a floor/slope. Lift inside the body (+4 first,
    // since the player's body extends upward from feet), so standing on an upper-story floor (z == lower.ceiling == upper.floor)
    // resolves cleanly into the upper sector.
    constexpr float offsets[4]{4.0f, 16.0f, 32.0f, 0.0f};
    for (const float dz : offsets) {
        const Vec3 probe{feet[0], feet[1], static_cast<float>(static_cast<double>(feet[2]) + dz)};
        int best = -1;
        double bestMargin = -1.0;
        bool currentHit = false;
        for (std::size_t i = 0; i < count; ++i) {
            const double m = minPlaneMargin(planesOf(i), probe);
            if (!(m >= 0.0)) continue;
            if (haveCurrent && static_cast<int>(i) == currentSector) currentHit = true;
            if (best < 0 || m > bestMargin) { best = static_cast<int>(i); bestMargin = m; }
        }
        if (best >= 0) {
            resolvedProbe = probe;
            return currentHit ? currentSector : best;
        }
    }
    // Pass 3: contact fallback — leaning into a wall/corner or floating-point rounding just outside a plane (within player radius 16).
    constexpr float fallbackOffsets[2]{4.0f, 16.0f};
    for (const double tol : {-2.0, -16.0}) {
        for (const float dz : fallbackOffsets) {
            const Vec3 probe{feet[0], feet[1], static_cast<float>(static_cast<double>(feet[2]) + dz)};
            if (haveCurrent && minPlaneMargin(planesOf(static_cast<std::size_t>(currentSector)), probe) >= tol) {
                resolvedProbe = probe;
                return currentSector;
            }
            int best = -1;
            double bestMargin = tol;
            for (std::size_t i = 0; i < count; ++i) {
                const double m = minPlaneMargin(planesOf(i), probe);
                if (m >= tol && (best < 0 || m > bestMargin)) { best = static_cast<int>(i); bestMargin = m; }
            }
            if (best >= 0) {
                resolvedProbe = probe;
                return best;
            }
        }
    }
    // Pass 4: moving-lift / closing-door vertical lag fallback. The 160 ms presentation playout buffer can place `feet.z`
    // below a rising lift floor or above a closing door ceiling by more than 16 units while still horizontally inside the
    // sector's wall footprint. Match wall faces (matching KEX PointInSector) and nearest vertical plane within 128 units.
    const Vec3 probe{feet[0], feet[1], static_cast<float>(static_cast<double>(feet[2]) + 4.0)};
    for (const double wallTol : {0.0, -16.0}) {
        if (haveCurrent) {
            const auto sm = splitPlaneMargin(planesOf(static_cast<std::size_t>(currentSector)), probe);
            if (sm.hasWall && sm.hasVert && sm.wall >= wallTol && sm.vert >= -128.0) {
                resolvedProbe = probe;
                return currentSector;
            }
        }
        int best = -1;
        double bestVert = -128.0, bestWall = wallTol;
        for (std::size_t i = 0; i < count; ++i) {
            const auto sm = splitPlaneMargin(planesOf(i), probe);
            if (!sm.hasWall || !sm.hasVert || !(sm.wall >= wallTol) || !(sm.vert >= -128.0)) continue;
            if (best < 0 || sm.vert > bestVert || (sm.vert == bestVert && sm.wall > bestWall)) {
                best = static_cast<int>(i);
                bestVert = sm.vert;
                bestWall = sm.wall;
            }
        }
        if (best >= 0) {
            resolvedProbe = probe;
            return best;
        }
    }
    return -1;
}

template <class PlanesOf>
inline int selectBodySector(std::size_t count, PlanesOf&& planesOf, const Vec3& feet, int currentSector, Vec3& resolvedProbe) noexcept {
    return selectBodySector(count, static_cast<PlanesOf&&>(planesOf), feet, currentSector, resolvedProbe, [](int) noexcept { return false; });
}

inline bool fits(std::span<const Plane> planes, const Vec3& p) noexcept {
    if (!finite(p)) return false;
    for (const auto& f : planes) {
        for (double v : f) if (!std::isfinite(v)) return false;
        for (unsigned corner = 0; corner != 8; ++corner) {
            // JS adds AABB offsets to the widened float inputs in double precision. Casting corners
            // back to float before the plane test could incorrectly accept a point on a tight face.
            const double x = static_cast<double>(p[0]) + ((corner & 1u) ? 12.0 : -12.0);
            const double y = static_cast<double>(p[1]) + ((corner & 2u) ? 12.0 : -12.0);
            const double z = static_cast<double>(p[2]) + ((corner & 4u) ? 24.0 : -24.0);
            if (!(f[0] * x + f[1] * y + f[2] * z + f[3] >= 0.0)) return false;
        }
    }
    return true;
}

inline float normalizeYaw(float yaw) noexcept {
    // Literal numeric mapping from net_mapping58b.js, including the second remainder and the
    // single float32 rounding at the end. fmod has the JS remainder sign convention.
    constexpr double pi = 3.141592653589793238462643383279502884;
    constexpr double twoPi = 2.0 * pi;
    return static_cast<float>(std::fmod(std::fmod(static_cast<double>(yaw) + pi, twoPi) + twoPi, twoPi) - pi);
}

inline bool teleport(const Vec3& from, const Vec3& to) noexcept {
    // NaN/Infinity must never select native_step; JS mode() likewise rejects distance<=limit.
    if (!finite(from) || !finite(to)) return true;
    const double dx = static_cast<double>(from[0]) - static_cast<double>(to[0]);
    const double dy = static_cast<double>(from[1]) - static_cast<double>(to[1]);
    const double dz = static_cast<double>(from[2]) - static_cast<double>(to[2]);
    return !(std::hypot(dx, dy, dz) <= 160.0);
}

enum class Phase : std::uint32_t {
    Waiting = 0, Spawning = 1, Live = 2, Pending = 3,
    Retiring = 4, Retired = 5, Blocked = 6, Exit = 7
};

struct Lifetime {
    Phase phase{Phase::Waiting};
    std::uintptr_t actor{}, node{}, retireNode{};
    bool spawnAttempted{}, removeAttempted{};

    bool beginSpawn() noexcept {
        if (phase != Phase::Waiting || spawnAttempted) return false;
        spawnAttempted = true; // Budget is consumed before the factory may run or throw.
        phase = Phase::Spawning;
        return true;
    }

    bool acceptSpawn(std::uintptr_t a, std::uintptr_t n) noexcept {
        if (phase != Phase::Spawning || !spawnAttempted) return false;
        if (!a || !n) { block(); return false; }
        // These are already validated opaque tokens, not a substitute for native identity checks.
        actor = a;
        node = n;
        phase = Phase::Live;
        return true;
    }

    bool beginRemove() noexcept {
        if (phase != Phase::Live || !actor || !node || removeAttempted) return false;
        removeAttempted = true; // No retry after an exception or an indeterminate native result.
        phase = Phase::Pending;
        return true;
    }

    bool poolReturn(std::uintptr_t a, bool controlled) noexcept {
        if (!a || a != actor) return false;
        const auto oldNode = node;
        const bool canRetire = controlled && phase == Phase::Pending && removeAttempted && oldNode;
        // The caller invokes this BEFORE the PoolReturn trampoline. No later callback may observe
        // the Actor or its reciprocal node as live, even if that trampoline faults or reenters.
        actor = 0;
        node = 0;
        retireNode = 0;
        if (canRetire) {
            retireNode = oldNode;
            phase = Phase::Retiring;
        } else {
            phase = Phase::Blocked;
        }
        return true; // Matched our Actor; phase says whether retirement may be checked.
    }

    bool finishRetirement(bool payloadNull, int refs, int inUse, int occurrences) noexcept {
        const bool pending = phase == Phase::Retiring && retireNode != 0;
        retireNode = 0; // Consume the post-PoolReturn read token even if postconditions fail.
        if (!pending) return false;
        const bool retired = payloadNull && refs == 0 && inUse == 0 && occurrences == 0;
        phase = retired ? Phase::Retired : Phase::Blocked;
        return retired;
    }

    void block() noexcept {
        actor = node = retireNode = 0;
        phase = Phase::Blocked;
    }

    void worldExit() noexcept {
        actor = node = retireNode = 0;
        phase = Phase::Exit;
    }
};

} // namespace pse::bounded
