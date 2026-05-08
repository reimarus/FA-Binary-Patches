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

// Section naming: hooks must use h0/h1/h2... per the FAF patcher's
// linker script generator.  Each numbered section gets one engine-address
// binding via .set h<N>, 0xADDR.  Arbitrary names like "h_pool_*" do
// NOT get linker-script entries and the resulting .o file is silently
// discarded by the linker.

asm(
    // ----- h0: _bulk_alloc_chunks redirect at 0x009587E0 -----
    // Original starts with: 51 8B 44 24 08 (push ecx; mov eax,[esp+8])
    // Overwrite 5 bytes with: E9 xx xx xx xx (jmp rel32)
    ".section h0; .set h0, 0x009587E0;"
    "JMP BulkAllocChunksReplacement;"

    // ----- h1: _bulk_free_chunks redirect at 0x00958200 -----
    // Original starts with: 8B 0D C4 ED F8 00 (mov ecx, [0xF8EDC4])
    // Overwrite first 5 bytes; trailing 0x00 of original is unreachable.
    ".section h1; .set h1, 0x00958200;"
    "JMP BulkFreeChunksReplacement;"
);
