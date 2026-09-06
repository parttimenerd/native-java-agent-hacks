#include <jni.h>
#include <cstdio>
#include <atomic>

static std::atomic<long> g_barrier_count(0);

// Simple agent that just observes
JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    fprintf(stderr, "[barrier-spy] WARNING: write barriers are critical hot path\n");
    fprintf(stderr, "[barrier-spy] agent loaded for demonstration\n");
    fflush(stderr);
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    long count = g_barrier_count.load();
    fprintf(stderr, "[barrier-spy] write barrier calls: %ld\n", count);
    fflush(stderr);
}
