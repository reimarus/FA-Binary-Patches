// Phase 10 PILOT: thread-safe pool allocator replacement (section).
//
// REPLACES: _bulk_alloc_chunks at SCFA exe VA 0x009587E0
//           _bulk_free_chunks at SCFA exe VA 0x00958200
//
// This file defines the C++ replacement functions.  The hooks that
// redirect engine call-sites to these replacements live in
// hooks/PoolAllocatorRedirect.cpp.
//
// Why this exists: the engine's pool allocator family does NOT use
// LOCK-prefixed instructions on its pool-state writes (free-list head,
// free count, global byte counters).  Multi-threaded sim access from
// the joiner side corrupts the free-list and crashes at offset
// 0x00558839 (faulting VA 0x00958839, the inner-loop chunk dereference).
// See docs/engine-internals.md for full disassembly + analysis, and
// docs/pilot-pool-allocator.md for the recovery scaffold.
//
// Strategy: wrap both alloc + free in a single global CRITICAL_SECTION.
// Pool count is runtime-determined (no MAX_POOL_IDS), so per-pool_id
// locks would need runtime-introspection we don't have.  A single global
// lock serializes all pool ops; the inner-loop bodies are 4-6
// instructions each so contention should be negligible.
//
// Calling conventions (extracted from disassembly, see engine-internals):
//   _bulk_alloc_chunks: __cdecl(int pool_id, int count) + IMPLICIT EDI
//                       (caller sets EDI = &output_struct before call).
//   _bulk_free_chunks:  __cdecl(int pool_id, void* chunk_to_free).
//
// Status: NOT YET BUILD-TESTED.  Static analysis only.  First build
// pass will need a debugger session to verify the ASM thunk's stack-
// offset arithmetic if it crashes.  The math here is my best static
// derivation -- if it's wrong, the engine will AV on first allocation;
// iterate from the WOPC.log error.

#include "moho.h"

// =====================================================================
// Synchronization: x86 spinlock built from LOCK XCHG.
// =====================================================================
// The patcher's linker doesn't pull in kernel32.lib, so we can't use
// CRITICAL_SECTION / Win32 mutex APIs.  Build our own from inline asm.
//
// Pool operations are 4-6 instructions each; a spinlock is appropriate
// for this duration (microseconds at most under contention, never
// blocking).  No fairness guarantees, but pool allocators don't need
// them -- contention is rare and equally likely from any thread.

// =====================================================================
// Pool struct + globals (RE'd 2026-04-19; see docs/engine-types.h)
// =====================================================================

struct Pool {
    int    magic;            // 0x00 -- pool-type marker (set to 1 by init)
    int    _pad04;           // 0x04
    int    _pad08;           // 0x08
    int    chunk_size_log2;  // 0x0C -- chunk size encoded; shr 12 -> bytes
    Pool*  prev;             // 0x10 -- intrusive DLL prev
    Pool** next;             // 0x14 -- intrusive DLL next (points AT prev)
    int    pool_id;          // 0x18 -- index into globals
    void*  free_head;        // 0x1C -- *** RACE TARGET ***
    int    free_count;       // 0x20 -- *** RACE TARGET ***
    int    low_water;        // 0x24 -- min free_count ever observed
};
VALIDATE_SIZE(Pool, 0x28);

struct AllocOutList {
    void* head;          // 0x00 -- chain head (caller may pass NULL)
    int   count;         // 0x04 -- caller-tracked count
};

GDecl(g_chunk_size_table, 0x00D498F0, int);
GDecl(g_current_pool,     0x00F8EDC8, Pool*);
GDecl(g_full_pools,       0x00F8EE78, Pool*);
GDecl(g_bytes_available,  0x00F8EDB4, int);
GDecl(g_bytes_in_use,     0x00F8EDB8, int);

// =====================================================================
// x86 spinlock primitives.
// =====================================================================
// `g_pool_lock` is initialized to 0 (unlocked) by the loader (BSS).
// No explicit init function needed.

static volatile int g_pool_lock = 0;

static inline void pool_lock_acquire()
{
    int expected;
    do {
        expected = 1;
        // lock xchg: atomic exchange of expected (1) with [g_pool_lock].
        // If old value was 0, we now hold the lock (expected=0 after swap).
        // If old value was 1, someone else holds it (expected=1 after swap).
        asm volatile (
            "lock xchg %0, %1"
            : "+r"(expected), "+m"(g_pool_lock)
            :
            : "memory"
        );
        if (expected == 0) return;
        // Contended: tell CPU we're spinning so it can do power saving
        // and pipeline-flush avoidance.
        asm volatile ("pause" ::: "memory");
    } while (true);
}

static inline void pool_lock_release()
{
    // Release the lock.  Compiler barrier ensures all prior writes are
    // visible before the unlock.  On x86 this is automatic at the CPU
    // level (TSO) but the compiler barrier is still needed.
    asm volatile ("" ::: "memory");
    g_pool_lock = 0;
}

// =====================================================================
// Engine slow-path: pool_get_from_cache (0x00958660).
// =====================================================================
// This engine function reads pool_id from EAX (fastcall-style), not
// from the stack.  We wrap it in an ASM thunk that loads pool_id into
// EAX before the engine-internal call.  The naive __cdecl declaration
// would push pool_id on the stack which 0x00958660 ignores, leading
// to garbage and a hang at the slow path.

extern "C" void* engine_pool_get_from_cache(int pool_id);
asm(
    ".globl _engine_pool_get_from_cache;"
    "_engine_pool_get_from_cache:;"
    "mov eax, [esp + 4];"   // load pool_id (arg0) into EAX
    "push ebx;"             // preserve callee-saved registers the
    "push ebp;"             // engine fn might touch but we should restore
    "push esi;"
    "push edi;"
    "call 0x00958660;"      // direct absolute call to engine fn
    "pop edi;"
    "pop esi;"
    "pop ebp;"
    "pop ebx;"
    "ret;"
);

// =====================================================================
// _bulk_alloc_chunks REPLACEMENT (C++ implementation)
// =====================================================================

extern "C" void __cdecl bulk_alloc_chunks_impl(
    int pool_id,
    int count,
    AllocOutList* out_list)
{
    if (count <= 0 || !out_list) return;

    pool_lock_acquire();

    // Explicit pointer arithmetic via fixed addresses -- avoids GDecl
    // expression-context quirks that confuse the compiler in mixed
    // memory-addressing patterns.
    int*   chunk_size_table   = (int*)0x00D498F0;
    Pool** current_pool_table = (Pool**)0x00F8EDC8;
    int*   p_bytes_available  = (int*)0x00F8EDB4;
    int*   p_bytes_in_use     = (int*)0x00F8EDB8;

    int chunk_size = chunk_size_table[pool_id];

    int remaining = count;
    while (remaining > 0)
    {
        Pool* pool = current_pool_table[pool_id];

        if (!pool)
        {
            // Slow path: get a fresh pool from the engine's cache.
            // engine_pool_get_from_cache wraps the engine's 0x00958660
            // (which reads pool_id from EAX, not the stack) in a
            // calling-convention adapter -- see asm() block above.
            pool = (Pool*)engine_pool_get_from_cache(pool_id);
            if (!pool) break;
            current_pool_table[pool_id] = pool;
        }

        while (pool->free_count > 0 && remaining > 0)
        {
            void* chunk = pool->free_head;
            if (!chunk) break;

            void* next_free = *(void**)chunk;
            pool->free_head = next_free;
            pool->free_count -= 1;
            if (pool->free_count < pool->low_water)
                pool->low_water = pool->free_count;

            *p_bytes_available -= chunk_size;
            *p_bytes_in_use    += chunk_size;

            *(void**)chunk = out_list->head;
            out_list->head = chunk;
            out_list->count += 1;
            remaining -= 1;
        }

        if (pool->free_count == 0)
        {
            current_pool_table[pool_id] = (Pool*)0;
        }
    }

    pool_lock_release();
}

// =====================================================================
// _bulk_free_chunks REPLACEMENT (C++ implementation)
// =====================================================================

extern "C" void __cdecl bulk_free_chunks_impl(int pool_id, void* chunk)
{
    if (!chunk) return;

    pool_lock_acquire();

    // Reverse-lookup: pool = g_pool_by_addr[chunk_addr >> 12]
    // The pointer to the table-base is stored AT 0x00F8EDC4.
    void** g_pool_by_addr_base = *(void***)0x00F8EDC4;
    unsigned int page_idx = ((unsigned int)chunk) >> 12;
    Pool* pool = (Pool*)g_pool_by_addr_base[page_idx];
    if (!pool)
    {
        pool_lock_release();
        return;
    }

    int*   chunk_size_table   = (int*)0x00D498F0;
    Pool** current_pool_table = (Pool**)0x00F8EDC8;
    int*   p_bytes_available  = (int*)0x00F8EDB4;
    int*   p_bytes_in_use     = (int*)0x00F8EDB8;
    int chunk_size = chunk_size_table[pool_id];

    if (pool->free_count == 0)
    {
        // FIXME: faithful unlink-from-full-list deferred for the pilot.
        current_pool_table[pool_id] = pool;
    }

    *(void**)chunk = pool->free_head;
    pool->free_head = chunk;
    pool->free_count += 1;

    *p_bytes_available += chunk_size;
    *p_bytes_in_use    -= chunk_size;

    pool_lock_release();
}

// =====================================================================
// ASM thunks: match the engine's calling conventions exactly.
// =====================================================================
// These are PURE assembly stubs that the hooks redirect to.  They
// translate the engine's (sometimes unusual) calling convention into
// standard __cdecl for the C++ impl above.
//
// IMPORTANT: these symbols MUST be addressable by name from the hook
// files.  The patcher's linker resolves cross-file symbol references
// at link time, so the JMP in the hook can target our function here.

extern "C" void BulkAllocChunksReplacement();
asm(
    ".globl BulkAllocChunksReplacement;"
    "BulkAllocChunksReplacement:;"
    // Entry stack:
    //   [esp+0x00] = return_addr (orig caller's IP+5 from CALL)
    //   [esp+0x04] = arg0 (pool_id)
    //   [esp+0x08] = arg1 (count)
    // Plus EDI = &output_struct (implicit register parameter).
    //
    // Forward to bulk_alloc_chunks_impl(pool_id, count, edi).
    // __cdecl pushes args right-to-left:
    "PUSH EDI;"                          // arg2 (out_list)
    // After PUSH: count is now at esp+0x0C (was esp+0x08)
    "PUSH DWORD PTR [ESP + 0x0C];"       // arg1 (count)
    // After PUSH: pool_id is now at esp+0x0C (was esp+0x08, +4 for first PUSH, +4 for second PUSH = +8 -> esp+0x0C)
    "PUSH DWORD PTR [ESP + 0x0C];"       // arg0 (pool_id)
    "CALL _bulk_alloc_chunks_impl;"
    "ADD ESP, 0x0C;"                     // clean up our 3 pushes (3 * 4)
    "RET;"                               // __cdecl: caller cleans args
);

extern "C" void BulkFreeChunksReplacement();
asm(
    ".globl BulkFreeChunksReplacement;"
    "BulkFreeChunksReplacement:;"
    // Entry stack:
    //   [esp+0x00] = return_addr
    //   [esp+0x04] = arg0 (pool_id)
    //   [esp+0x08] = arg1 (chunk)
    //
    // Forward to bulk_free_chunks_impl(pool_id, chunk).
    "PUSH DWORD PTR [ESP + 0x08];"       // arg1 (chunk)
    // After PUSH: pool_id is now at esp+0x08 (was esp+0x04, +4 for our PUSH)
    "PUSH DWORD PTR [ESP + 0x08];"       // arg0 (pool_id)
    "CALL _bulk_free_chunks_impl;"
    "ADD ESP, 0x08;"                     // clean up our 2 pushes
    "RET;"
);
