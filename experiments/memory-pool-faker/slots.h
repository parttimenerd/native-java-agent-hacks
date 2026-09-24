// Vtable slots used by memory-pool-faker.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec G1EDEN_POOL_GET_MEMORY_USAGE = HP_SLOT(G1EdenPool, get_memory_usage);
