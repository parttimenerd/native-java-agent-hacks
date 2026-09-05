/*
 * slot_descriptors.h — canonical hp::VtableSlot table for all native-java-agent-hacks agents.
 *
 * Every descriptor carries the expected slot index, the mangled method symbol used to
 * verify (and auto-recover) the slot at runtime, and a human-readable description for
 * diagnostics.  Slot numbers are valid for SapMachine 25 aarch64 macOS.
 *
 * Usage:
 *   #include "hotpatch/slot_descriptors.h"
 *   hp::InstanceVtablePatch p;
 *   p.apply(thread, hp::slots::JAVATHREAD_NAME, (void*)my_fn, 35);
 *
 * Bulk verification at startup:
 *   for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++)
 *       hp::find_vtable_slot(hp::slots::ALL_SLOTS[i]);
 */

#pragma once

#include "hotpatch.h"

namespace hp {
namespace slots {

// ── JavaThread ─────────────────────────────────────────────────────────────────

inline const VtableSlot JAVATHREAD_IS_HIDDEN = {
    "libjvm",
    "__ZTV10JavaThread",
    10,
    "__ZNK6Thread28is_hidden_from_external_viewEv",
    "JavaThread::is_hidden_from_external_view()"
};

inline const VtableSlot JAVATHREAD_NAME = {
    "libjvm",
    "__ZTV10JavaThread",
    22,
    "__ZNK10JavaThread4nameEv",
    "JavaThread::name()"
};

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

inline const VtableSlot VMOP_G1_COLLECT_FOR_ALLOC_DOIT = {
    "libjvm",
    "__ZTV25VM_G1CollectForAllocation",
    0,
    "__ZN25VM_G1CollectForAllocation4doitEv",
    "VM_G1CollectForAllocation::doit()"
};

inline const VtableSlot VMOP_G1_COLLECT_FULL_DOIT = {
    "libjvm",
    "__ZTV16VM_G1CollectFull",
    0,
    "__ZN16VM_G1CollectFull4doitEv",
    "VM_G1CollectFull::doit()"
};

// ── defaultStream ──────────────────────────────────────────────────────────────

inline const VtableSlot DEFAULT_STREAM_WRITE = {
    "libjvm",
    "__ZTV13defaultStream",
    1,
    "__ZN13defaultStream5writeEPKcm",
    "defaultStream::write(const char*, size_t)"
};

// ── VM_Operation ───────────────────────────────────────────────────────────────

inline const VtableSlot VM_OPERATION_DOIT_PROLOGUE = {
    "libjvm",
    "__ZTV12VM_Operation",
    1,
    "__ZN12VM_Operation13doit_prologueEv",
    "VM_Operation::doit_prologue()"
};

inline const VtableSlot VM_OPERATION_DOIT_EPILOGUE = {
    "libjvm",
    "__ZTV12VM_Operation",
    2,
    "__ZN12VM_Operation13doit_epilogueEv",
    "VM_Operation::doit_epilogue()"
};

// ── All slots (for bulk verification) ─────────────────────────────────────────

inline const VtableSlot ALL_SLOTS[] = {
    JAVATHREAD_IS_HIDDEN,
    JAVATHREAD_NAME,
    G1HEAP_COLLECT,
    G1HEAP_DO_FULL,
    VMOP_G1_COLLECT_FOR_ALLOC_DOIT,
    VMOP_G1_COLLECT_FULL_DOIT,
    DEFAULT_STREAM_WRITE,
    VM_OPERATION_DOIT_PROLOGUE,
    VM_OPERATION_DOIT_EPILOGUE,
};

inline constexpr int N_ALL_SLOTS = 9;

} // namespace slots
} // namespace hp
