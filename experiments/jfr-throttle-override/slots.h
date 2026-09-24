// Vtable slots used by jfr-throttle-override.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec JFR_EVENT_THROTTLER_NEXT_WINDOW =
    HP_SLOT_ARGS(JfrEventThrottler, next_window_params, JfrSamplerWindow);
