/*
 * hotpatch/slots/misc.h — VtableSlot descriptors for miscellaneous JVM virtuals.
 * Verified on SapMachine 25 aarch64 macOS.
 */
#pragma once
#include "../hotpatch.h"

namespace hp {
namespace slots {

// ── defaultStream ──────────────────────────────────────────────────────────────

// ← used by experiments/structured-jvm-log-bridge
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

// ── SuspendThreadHandshake ────────────────────────────────────────────────────

// Delivers JVMTI SuspendThread to one thread. Runs ON the target thread at
// its next safepoint poll.
// PORT NOTE (source-verified on jdk-28+13): the class was renamed to
// SuspendThreadHandshakeClosure (__ZTV29SuspendThreadHandshakeClosure).
// This descriptor's symbol will NOT resolve on JDK >= 26 builds.
// ← used by experiments/suspend-immunity
inline const VtableSlot SUSPENDTHREAD_DO_THREAD = {
    "libjvm",
    "__ZTV22SuspendThreadHandshake",
    0,
    "__ZN22SuspendThreadHandshake9do_threadEP6Thread",
    "SuspendThreadHandshake::do_thread(Thread*)"
};

// ← used by experiments/exception-suppressor
inline const VtableSlot ASYNC_EXCEPTION_DO_THREAD = {
    "libjvm",
    "__ZTV23AsyncExceptionHandshake",
    0,
    "__ZN23AsyncExceptionHandshake9do_threadEP6Thread",
    "AsyncExceptionHandshake::do_thread(Thread*)"
};

} // namespace slots
} // namespace hp
