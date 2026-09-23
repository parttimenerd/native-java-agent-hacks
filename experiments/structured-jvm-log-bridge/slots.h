// Vtable slots used by structured-jvm-log-bridge.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot DEFAULT_STREAM_WRITE = {"libjvm", "__ZTV13defaultStream",
                                                    "__ZN13defaultStream5writeEPKcm",
                                                    "defaultStream::write(const char*, size_t)"};
