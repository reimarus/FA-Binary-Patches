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

// ============================================================================
// Zero collision system — permanently remove collision for marked units
// ============================================================================

// Maximum units tracked (engineers + similar — 512 is way more than needed)
#define MAX_ZERO_COL_UNITS 512

static uint32_t g_zeroColIds[MAX_ZERO_COL_UNITS];
static int g_zeroColCount = 0;
bool g_zeroColEnabled = false;

static bool ZeroColContains(uint32_t id) {
    for (int i = 0; i < g_zeroColCount; i++) {
        if (g_zeroColIds[i] == id) return true;
    }
    return false;
}

static void ZeroColAdd(uint32_t id) {
    if (g_zeroColCount >= MAX_ZERO_COL_UNITS) return;
    if (ZeroColContains(id)) return;
    g_zeroColIds[g_zeroColCount++] = id;
}

static void ZeroColRemove(uint32_t id) {
    for (int i = 0; i < g_zeroColCount; i++) {
        if (g_zeroColIds[i] == id) {
            g_zeroColIds[i] = g_zeroColIds[--g_zeroColCount];
            return;
        }
    }
}

/**
 * WopcSetZeroCollisionEnabled(enabled)
 *
 * Master switch for the zero collision system.
 * When enabled, units marked via WopcMarkZeroCollision will have their
 * collision permanently removed.  When disabled, clears all marks.
 */
int WopcSetZeroCollisionEnabled(lua_State *L) {
    g_zeroColEnabled = lua_toboolean(L, 1) != 0;
    if (!g_zeroColEnabled) g_zeroColCount = 0;
    return 0;
}

/**
 * unit:WopcMarkZeroCollision()
 *
 * Mark a unit for permanent zero collision.  Immediately removes its
 * collision shape and registers it so any future RevertCollisionShape
 * calls are intercepted.  Call from OnCreate for engineer units.
 *
 * Implemented in C++ for reliability — the engine cannot undo this
 * through internal collision reset paths.
 */
int WopcMarkZeroCollision(lua_State *L) {
    if (!g_zeroColEnabled) return 0;

    auto res = GetCScriptObject<Unit>(L, 1);
    if (res.IsFail()) return 0;

    // Entity::EntityID is at raw offset 0x68 in the Entity base class
    uint32_t entityId = GetField<uint32_t>(res.object, 8 + 0x68);
    ZeroColAdd(entityId);

    // Call self:SetCollisionShape('None') via the Lua method
    lua_pushstring(L, "SetCollisionShape");
    lua_gettable(L, 1);        // self["SetCollisionShape"]
    lua_pushvalue(L, 1);       // self
    lua_pushstring(L, "None"); // shape type
    lua_call(L, 2, 0);

    return 0;
}

/**
 * unit:WopcUnmarkZeroCollision()
 *
 * Remove a unit from the zero collision set.  After this, normal
 * collision behavior resumes.  Call unit:RevertCollisionShape()
 * afterward to restore blueprint defaults.
 */
int WopcUnmarkZeroCollision(lua_State *L) {
    auto res = GetCScriptObject<Unit>(L, 1);
    if (res.IsFail()) return 0;

    uint32_t entityId = GetField<uint32_t>(res.object, 8 + 0x68);
    ZeroColRemove(entityId);
    return 0;
}

/**
 * unit:WopcIsZeroCollision() -> bool
 *
 * Check if a unit is in the zero collision set.
 */
int WopcIsZeroCollision(lua_State *L) {
    if (!g_zeroColEnabled) {
        lua_pushboolean(L, 0);
        return 1;
    }
    auto res = GetCScriptObject<Unit>(L, 1);
    if (res.IsFail()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    uint32_t entityId = GetField<uint32_t>(res.object, 8 + 0x68);
    lua_pushboolean(L, ZeroColContains(entityId) ? 1 : 0);
    return 1;
}

// ============================================================================
// Register Lua functions
// ============================================================================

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

SimRegFunc WopcSetZeroCollisionEnabledReg{
    "WopcSetZeroCollisionEnabled",
    "Enable/disable zero collision system for marked units",
    WopcSetZeroCollisionEnabled};

// Unit method registrations (called as unit:MethodName())
using UnitMethodReg = SimRegFuncT<0x00E2D550, 0x00F8D704>;

UnitMethodReg WopcMarkZeroCollisionReg{
    "WopcMarkZeroCollision",
    "Mark unit for permanent zero collision (C++ enforced)",
    WopcMarkZeroCollision,
    "Unit"};

UnitMethodReg WopcUnmarkZeroCollisionReg{
    "WopcUnmarkZeroCollision",
    "Remove unit from zero collision set",
    WopcUnmarkZeroCollision,
    "Unit"};

UnitMethodReg WopcIsZeroCollisionReg{
    "WopcIsZeroCollision",
    "Check if unit has zero collision",
    WopcIsZeroCollision,
    "Unit"};
