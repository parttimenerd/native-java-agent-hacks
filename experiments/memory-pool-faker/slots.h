// Vtable slots used by memory-pool-faker.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot G1EDEN_POOL_GET_MEMORY_USAGE = {"libjvm", "__ZTV10G1EdenPool",
                                                            "__ZN10G1EdenPool16get_memory_usageEv",
                                                            "G1EdenPool::get_memory_usage()"};
