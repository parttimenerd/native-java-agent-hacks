/*
 * hotpatch/slots/g1.h — VtableSlot descriptors for G1 GC internals.
 * Verified on SapMachine 25 aarch64 macOS.
 */
#pragma once
#include "../hotpatch.h"

namespace hp {
namespace slots {

// ── G1CollectedHeap ────────────────────────────────────────────────────────────

inline const VtableSlot G1HEAP_COLLECT = {
    "libjvm",
    "__ZTV15G1CollectedHeap",
    23,
    "__ZN15G1CollectedHeap7collectEN7GCCause5CauseE",
    "G1CollectedHeap::collect(GCCause::Cause)"
};

inline const VtableSlot G1HEAP_DO_FULL = {
    "libjvm",
    "__ZTV15G1CollectedHeap",
    24,
    "__ZN15G1CollectedHeap18do_full_collectionEb",
    "G1CollectedHeap::do_full_collection(bool)"
};

// ── VM operations ──────────────────────────────────────────────────────────────

// ← used by experiments/gc-phase-tracer
inline const VtableSlot VMOP_G1_COLLECT_FOR_ALLOC_DOIT = {
    "libjvm",
    "__ZTV25VM_G1CollectForAllocation",
    0,
    "__ZN25VM_G1CollectForAllocation4doitEv",
    "VM_G1CollectForAllocation::doit()"
};

// ← used by experiments/gc-phase-tracer
inline const VtableSlot VMOP_G1_COLLECT_FULL_DOIT = {
    "libjvm",
    "__ZTV16VM_G1CollectFull",
    0,
    "__ZN16VM_G1CollectFull4doitEv",
    "VM_G1CollectFull::doit()"
};

// ── G1EdenPool ────────────────────────────────────────────────────────────────

// ← used by experiments/memory-pool-faker
inline const VtableSlot G1EDEN_POOL_GET_MEMORY_USAGE = {
    "libjvm",
    "__ZTV10G1EdenPool",
    4,
    "__ZN10G1EdenPool16get_memory_usageEv",
    "G1EdenPool::get_memory_usage()"
};

} // namespace slots
} // namespace hp
