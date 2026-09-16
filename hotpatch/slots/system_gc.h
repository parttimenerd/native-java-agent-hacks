/*
 * hotpatch/slots/system_gc.h — VtableSlot descriptors for system GC commands.
 * Verified on SapMachine 25 aarch64 macOS.
 */
#pragma once
#include "../hotpatch.h"

namespace hp {
namespace slots {

// Handler for `jcmd <pid> GC.run` — the operator-facing explicit-GC trigger.
// ← used by experiments/system-gc-guard, experiments/explicit-gc-rate-limiter
inline const VtableSlot SYSTEMGC_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV12SystemGCDCmd",
    2,
    "__ZN12SystemGCDCmd7executeE10DCmdSourceP10JavaThread",
    "SystemGCDCmd::execute(DCmdSource, JavaThread*)"
};

} // namespace slots
} // namespace hp
