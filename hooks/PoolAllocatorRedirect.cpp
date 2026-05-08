// Phase 10 PILOT: pool allocator hook redirects.
//
// PAIRED WITH: section/PoolAllocatorSafe.cpp
//
// These hooks overwrite the first 5 bytes of two engine pool functions
// with `JMP <our_replacement>`.  The replacements (in the section file)
// then forward to thread-safe C++ implementations.
//
// The 5-byte JMP form (E9 + rel32) replaces the engine's prologue.  The
// remaining ~500 bytes of the original function bodies become unreachable
// dead code -- harmless, just wasted space.  We could NOP them out for
// hygiene but it's not necessary.
//
// IMPORTANT: the original functions are reached EXCLUSIVELY via indirect
// dispatch through a runtime-populated function-pointer table (see
// docs/engine-internals.md, "Reachability: indirect dispatch only").
// That means:
// 1. The function pointer in the engine's allocator vtable still points
//    to 0x009587E0 / 0x00958200.
// 2. When the engine calls through that vtable, execution lands on our
//    JMP instructions.
// 3. The JMP redirects to our safe replacements.
// 4. All call sites are intercepted with this single 5-byte change per
//    function -- no need to find and patch 50 different call sites.
//
// Status: NOT YET BUILD-TESTED.  Static analysis only.  See
// docs/pilot-pool-allocator.md for the verification plan.

asm(
    // ----- _bulk_alloc_chunks redirect -----
    // Original at 0x009587E0 starts with:
    //   51 8B 44 24 08      push ecx; mov eax, [esp+8]    (5 bytes)
    // We overwrite all 5 bytes with:
    //   E9 xx xx xx xx      jmp BulkAllocChunksReplacement
    ".section h_pool_alloc_redirect;"
    ".set h_pool_alloc_redirect, 0x009587E0;"
    "JMP BulkAllocChunksReplacement;"

    // ----- _bulk_free_chunks redirect -----
    // Original at 0x00958200 starts with:
    //   8B 0D C4 ED F8 00   mov ecx, [0xF8EDC4]           (6 bytes)
    // We overwrite the first 5 bytes; the trailing 0x00 byte of the
    // original instruction becomes a stray byte but is unreachable
    // because our JMP transfers control before it executes.
    ".section h_pool_free_redirect;"
    ".set h_pool_free_redirect, 0x00958200;"
    "JMP BulkFreeChunksReplacement;"
);
