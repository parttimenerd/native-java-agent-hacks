/*
 * hotpatch/slots/jfr.h — VtableSlot descriptors for JFR diagnostic commands.
 * Verified on SapMachine 25 aarch64 macOS.
 */
#pragma once
#include "../hotpatch.h"

namespace hp {
namespace slots {

// JFR DCmd subclasses inherit execute() from JfrDCmd on this JVM build.

// ← used by experiments/jfr-start-policy-guard, experiments/attach-audit
inline const VtableSlot JFR_START_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV27JfrStartFlightRecordingDCmd",
    2,
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrStartFlightRecordingDCmd::execute(DCmdSource, JavaThread*) [inherited JfrDCmd::execute]"
};

// ← used by experiments/attach-audit
inline const VtableSlot JFR_CONFIGURE_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV30JfrConfigureFlightRecorderDCmd",
    2,
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrConfigureFlightRecorderDCmd::execute(DCmdSource, JavaThread*) [inherited JfrDCmd::execute]"
};

// ← used by experiments/attach-audit
inline const VtableSlot JFR_DUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV26JfrDumpFlightRecordingDCmd",
    2,
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrDumpFlightRecordingDCmd::execute(DCmdSource, JavaThread*) [inherited JfrDCmd::execute]"
};

// ← used by experiments/attach-audit
inline const VtableSlot JFR_STOP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV26JfrStopFlightRecordingDCmd",
    2,
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrStopFlightRecordingDCmd::execute(DCmdSource, JavaThread*) [inherited JfrDCmd::execute]"
};

// ← used by experiments/jfr-throttle-override
inline const VtableSlot JFR_EVENT_THROTTLER_NEXT_WINDOW = {
    "libjvm",
    "__ZTV17JfrEventThrottler",
    3,
    "__ZN17JfrEventThrottler18next_window_paramsEPK16JfrSamplerWindow",
    "JfrEventThrottler::next_window_params(...)"
};

// ← used by experiments/jfr-gz-writer
inline const VtableSlot JFR_SAFEPOINT_WRITE_DOIT = {
    "libjvm",
    "__ZTV28JfrSafepointWriteVMOperation",
    0,
    "__ZN28JfrSafepointWriteVMOperation4doitEv",
    "JfrSafepointWriteVMOperation::doit() [slot 0]"
};

// ← used by experiments/jfr-gz-writer
inline const VtableSlot JFR_SAFEPOINT_CLEAR_DOIT = {
    "libjvm",
    "__ZTV28JfrSafepointClearVMOperation",
    0,
    "__ZN28JfrSafepointClearVMOperation4doitEv",
    "JfrSafepointClearVMOperation::doit() [slot 0]"
};

} // namespace slots
} // namespace hp
