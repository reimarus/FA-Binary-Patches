/**
 * WopcPathfinding.cpp — WOPC pathfinding improvements.
 *
 * Phase 7: Tunable blocked timer, collision avoidance, and diagnostics.
 * All globals are configurable via Lua at game start (e.g., from quickstart).
 *
 * Part of the WOPC project: https://github.com/reimarus/withourpowerscombined
 */

#include "CObject.h"
#include "magic_classes.h"
#include "moho.h"
#include "global.h"

// ============================================================================
// Navigator status tracking
// ============================================================================

int g_setGoalCallsThisTick = 0;
int g_setGoalCallsLastTick = 0;
int g_totalPathRequests = 0;

// ============================================================================
// Blocked timer tuning
// ============================================================================

// Maximum ticks a unit waits when blocked before repathing.
// Vanilla uses the per-waypoint value at waypoint+0xE0 (typically 40-80 ticks).
// Lower = faster repath = less "stuck" feeling.  0 = use vanilla default.
int g_maxBlockedTicks = 0;

// Minimum ticks before first repath attempt.  If a unit hits a blocker,
// it waits at least this many ticks before giving up and repathing.
// Prevents thrashing (repath every tick).  Default 5 ticks.
int g_minBlockedTicks = 5;

// Counter: how many times units were forced to repath due to our timer override.
int g_blockedRepathCount = 0;

// ============================================================================
// Path smoothing
// ============================================================================

float g_pathSmoothingDist = 0.0f;

// ============================================================================
// Lua API
// ============================================================================

/**
 * GetPathfindingStats() -> table
 *
 * Returns pathfinding performance counters:
 *   calls_per_tick: SetGoal calls in the last tick
 *   total_requests: Total path requests since game start
 *   blocked_repaths: Times our timer override forced a repath
 *   max_blocked_ticks: Current blocked timer cap (0 = vanilla)
 *   min_blocked_ticks: Current minimum before repath
 */
int WopcGetPathfindingStats(lua_State *L) {
    lua_newtable(L);

    lua_pushstring(L, "calls_per_tick");
    lua_pushnumber(L, g_setGoalCallsLastTick);
    lua_settable(L, -3);

    lua_pushstring(L, "total_requests");
    lua_pushnumber(L, g_totalPathRequests);
    lua_settable(L, -3);

    lua_pushstring(L, "blocked_repaths");
    lua_pushnumber(L, g_blockedRepathCount);
    lua_settable(L, -3);

    lua_pushstring(L, "max_blocked_ticks");
    lua_pushnumber(L, g_maxBlockedTicks);
    lua_settable(L, -3);

    lua_pushstring(L, "min_blocked_ticks");
    lua_pushnumber(L, g_minBlockedTicks);
    lua_settable(L, -3);

    return 1;
}

/**
 * SetBlockedTimerTuning(max_ticks, min_ticks)
 *
 * Controls how long units wait when blocked before repathing.
 *   max_ticks: Cap on blocked wait time (0 = vanilla default, no cap)
 *   min_ticks: Minimum wait before repath (prevents thrashing, default 5)
 *
 * Example: SetBlockedTimerTuning(20, 3) — units repath after at most 20
 * ticks of being blocked (vanilla is often 40-80), but wait at least 3.
 */
int WopcSetBlockedTimerTuning(lua_State *L) {
    g_maxBlockedTicks = (int)luaL_optnumber(L, 1, 0);
    g_minBlockedTicks = (int)luaL_optnumber(L, 2, 5);
    if (g_minBlockedTicks < 1) g_minBlockedTicks = 1;
    return 0;
}

/**
 * SetPathSmoothingDistance(distance)
 *
 * Controls how aggressively waypoints are skipped during path following.
 * 0 = no smoothing (default, vanilla behavior).
 */
int WopcSetPathSmoothingDistance(lua_State *L) {
    g_pathSmoothingDist = luaL_optnumber(L, 1, 0.0);
    return 0;
}

/**
 * ResetPathfindingStats()
 */
int WopcResetPathfindingStats(lua_State *L) {
    g_setGoalCallsThisTick = 0;
    g_setGoalCallsLastTick = 0;
    g_totalPathRequests = 0;
    g_blockedRepathCount = 0;
    return 0;
}

// Register Lua functions
SimRegFunc WopcGetPathfindingStatsReg{
    "GetPathfindingStats", "Returns pathfinding performance counters",
    WopcGetPathfindingStats};

SimRegFunc WopcSetBlockedTimerTuningReg{
    "SetBlockedTimerTuning",
    "Set blocked timer tuning (max_ticks, min_ticks) — controls repath delay",
    WopcSetBlockedTimerTuning};

SimRegFunc WopcSetPathSmoothingDistReg{
    "SetPathSmoothingDistance",
    "Set path smoothing aggressiveness (0=vanilla, higher=smoother)",
    WopcSetPathSmoothingDistance};

SimRegFunc WopcResetPathfindingStatsReg{
    "ResetPathfindingStats", "Reset pathfinding performance counters",
    WopcResetPathfindingStats};
