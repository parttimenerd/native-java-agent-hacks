/*
 * hotpatch/slots/javathread.h — VtableSlot descriptors for JavaThread virtuals.
 * Verified on SapMachine 25 aarch64 macOS.
 */
#pragma once
#include "../hotpatch.h"

namespace hp {
namespace slots {

inline const VtableSlot JAVATHREAD_IS_HIDDEN = {
    "libjvm",
    "__ZTV10JavaThread",
    10,
    "__ZNK6Thread28is_hidden_from_external_viewEv",
    "JavaThread::is_hidden_from_external_view()"
};

inline const VtableSlot JAVATHREAD_NAME = {
    "libjvm",
    "__ZTV10JavaThread",
    22,
    "__ZNK10JavaThread4nameEv",
    "JavaThread::name()"
};

} // namespace slots
} // namespace hp
