// Vtable slots used by attach-audit.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot SYSTEMGC_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV12SystemGCDCmd",
    "__ZN12SystemGCDCmd7executeE10DCmdSourceP10JavaThread",
    "SystemGCDCmd::execute(DCmdSource, JavaThread*)"
};

static const hp::VtableSlot HEAPDUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV12HeapDumpDCmd",
    "__ZN12HeapDumpDCmd7executeE10DCmdSourceP10JavaThread",
    "HeapDumpDCmd::execute(DCmdSource, JavaThread*)"
};

static const hp::VtableSlot THREADDUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV14ThreadDumpDCmd",
    "__ZN14ThreadDumpDCmd7executeE10DCmdSourceP10JavaThread",
    "ThreadDumpDCmd::execute(DCmdSource, JavaThread*)"
};

static const hp::VtableSlot THREADDUMP_TO_FILE_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV20ThreadDumpToFileDCmd",
    "__ZN20ThreadDumpToFileDCmd7executeE10DCmdSourceP10JavaThread",
    "ThreadDumpToFileDCmd::execute(DCmdSource, JavaThread*)"
};

static const hp::VtableSlot JFR_START_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV27JfrStartFlightRecordingDCmd",
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrStartFlightRecordingDCmd::execute(DCmdSource, JavaThread*)"
};

static const hp::VtableSlot JFR_CONFIGURE_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV30JfrConfigureFlightRecorderDCmd",
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrConfigureFlightRecorderDCmd::execute(DCmdSource, JavaThread*)"
};

static const hp::VtableSlot JFR_DUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV26JfrDumpFlightRecordingDCmd",
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrDumpFlightRecordingDCmd::execute(DCmdSource, JavaThread*)"
};

static const hp::VtableSlot JFR_STOP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV26JfrStopFlightRecordingDCmd",
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrStopFlightRecordingDCmd::execute(DCmdSource, JavaThread*)"
};
