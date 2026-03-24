/**
 * WopcPathfinding.cpp — WOPC pathfinding research and improvements.
 *
 * Phase 7 proof-of-concept: intercept navigator calls to observe behavior
 * and expose new Lua functions for pathfinding control.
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

// Count of SetGoal calls per tick (for performance monitoring)
int g_setGoalCallsThisTick = 0;
int g_setGoalCallsLastTick = 0;
int g_totalPathRequests = 0;

// Configurable path smoothing threshold — units skip intermediate waypoints
// if the direct path to a later waypoint is unobstructed.
// Set via Lua: SetPathSmoothingDistance(distance)
float g_pathSmoothingDist = 0.0f;

// ============================================================================
// Lua API functions
// ============================================================================

/**
 * GetPathfindingStats() -> { calls_per_tick, total_requests }
 *
 * Returns a table with pathfinding performance counters.
 * Useful for debugging and performance monitoring.
 */
int WopcGetPathfindingStats(lua_State *L) {
    lua_newtable(L);

    lua_pushstring(L, "calls_per_tick");
    lua_pushnumber(L, g_setGoalCallsLastTick);
    lua_settable(L, -3);

    lua_pushstring(L, "total_requests");
    lua_pushnumber(L, g_totalPathRequests);
    lua_settable(L, -3);

    return 1;
}

/**
 * SetPathSmoothingDistance(distance)
 *
 * Controls how aggressively waypoints are skipped during path following.
 * 0 = no smoothing (default, vanilla behavior).
 * Higher values = more aggressive smoothing, smoother movement.
 */
int WopcSetPathSmoothingDistance(lua_State *L) {
    g_pathSmoothingDist = luaL_optnumber(L, 1, 0.0);
    return 0;
}

/**
 * ResetPathfindingStats()
 *
 * Resets all pathfinding performance counters.
 */
int WopcResetPathfindingStats(lua_State *L) {
    g_setGoalCallsThisTick = 0;
    g_setGoalCallsLastTick = 0;
    g_totalPathRequests = 0;
    return 0;
}

// Register Lua functions
SimRegFunc WopcGetPathfindingStatsReg{
    "GetPathfindingStats", "Returns pathfinding performance counters",
    WopcGetPathfindingStats};

SimRegFunc WopcSetPathSmoothingDistReg{
    "SetPathSmoothingDistance",
    "Set path smoothing aggressiveness (0=vanilla, higher=smoother)",
    WopcSetPathSmoothingDistance};

SimRegFunc WopcResetPathfindingStatsReg{
    "ResetPathfindingStats", "Reset pathfinding performance counters",
    WopcResetPathfindingStats};
