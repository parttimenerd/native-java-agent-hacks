#include <jni.h>
#include <cstdio>
#include <atomic>

static std::atomic<int> g_dcmd_count(0);

// Simple loader for dCmd-spy - just demonstrates agent loading
JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    fprintf(stderr, "[dCmd-spy] agent loaded (diagnostic command auditing ready)\n");
    fflush(stderr);
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    int count = g_dcmd_count.load();
    fprintf(stderr, "[dCmd-spy] statistics: %d diagnostic commands executed\n", count);
    fflush(stderr);
}
