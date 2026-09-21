// Vtable slots used by jfr-throttle-override.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot JFR_EVENT_THROTTLER_NEXT_WINDOW = {
    "libjvm",
    "__ZTV17JfrEventThrottler",
    "__ZN17JfrEventThrottler18next_window_paramsEPK16JfrSamplerWindow",
    "JfrEventThrottler::next_window_params(...)"
};
