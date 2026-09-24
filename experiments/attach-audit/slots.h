// Vtable slots used by attach-audit.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec SYSTEMGC_DCMD_EXECUTE =
    HP_SLOT_ARGS(SystemGCDCmd, execute, DCmdSource, JavaThread*);
static const hp::SlotSpec HEAPDUMP_DCMD_EXECUTE =
    HP_SLOT_ARGS(HeapDumpDCmd, execute, DCmdSource, JavaThread*);
static const hp::SlotSpec THREADDUMP_DCMD_EXECUTE =
    HP_SLOT_ARGS(ThreadDumpDCmd, execute, DCmdSource, JavaThread*);
static const hp::SlotSpec THREADDUMP_TO_FILE_DCMD_EXECUTE =
    HP_SLOT_ARGS(ThreadDumpToFileDCmd, execute, DCmdSource, JavaThread*);
// The JFR dcmds do not override execute() — the vtable slot points to the
// inherited JfrDCmd::execute implementation.
static const hp::SlotSpec JFR_START_DCMD_EXECUTE =
    HP_SLOT_INHERITED_ARGS(JfrStartFlightRecordingDCmd, JfrDCmd, execute, DCmdSource, JavaThread*);
// JfrConfigureFlightRecorderDCmd provides its own execute() override
// (verified via nm on libjvm — a local text symbol).
static const hp::SlotSpec JFR_CONFIGURE_DCMD_EXECUTE =
    HP_SLOT_ARGS(JfrConfigureFlightRecorderDCmd, execute, DCmdSource, JavaThread*);
static const hp::SlotSpec JFR_DUMP_DCMD_EXECUTE =
    HP_SLOT_INHERITED_ARGS(JfrDumpFlightRecordingDCmd, JfrDCmd, execute, DCmdSource, JavaThread*);
static const hp::SlotSpec JFR_STOP_DCMD_EXECUTE =
    HP_SLOT_INHERITED_ARGS(JfrStopFlightRecordingDCmd, JfrDCmd, execute, DCmdSource, JavaThread*);
