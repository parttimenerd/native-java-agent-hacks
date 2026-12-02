// Vtable slots used by handshake-watch.
#pragma once
#include "../../hotpatch/hotpatch.h"

// VM_HandshakeAllThreads is a concrete VM_Operation; its doit() slot runs the
// handshake on the VMThread.  Single inheritance -> the slot index is found by
// scanning this concrete vtable for its own doit override.
static const hp::SlotSpec HANDSHAKE_ALL_DOIT = HP_SLOT(VM_HandshakeAllThreads, doit);
