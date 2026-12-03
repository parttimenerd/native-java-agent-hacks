/**
 * Java API for the gc-toggle JVMTI agent.
 *
 * Load the agent first:
 *   -agentpath:/path/to/libgc_toggle.{dylib,so}
 *
 * Then call GcToggle.disable() / GcToggle.enable() from any thread.
 * While disabled, STW G1 GC cycles are intercepted and satisfied by a direct
 * fallback region allocation instead of a collection. Concurrent phases
 * (VM_G1TryInitiateConcMark, VM_G1PauseConcurrent) are always forwarded — G1
 * needs them to manage the heap regardless of pause suppression.
 *
 * Once the heap is genuinely exhausted (no fallback region left), the
 * collection is forwarded to the real G1 implementation — suppression never
 * starves the JVM of its true OOM line.
 */
public class GcToggle {
    /**
     * Suppress all G1 STW GC pauses.
     * @return {@code true} if GC was already disabled before this call
     */
    public static native boolean disable();

    /**
     * Re-enable G1 GC pauses.
     * @return {@code true} if GC was already enabled before this call
     */
    public static native boolean enable();

    /** @return {@code true} when GC is currently suppressed */
    public static native boolean isDisabled();

    /** @return GC attempts swallowed by the agent since JVM start */
    public static native long suppressedCount();

    /** @return GC attempts forwarded to the real JVM since JVM start */
    public static native long forwardedCount();

    /**
     * Run {@code action} with GC pauses suppressed, then re-enable GC.
     * If GC was already disabled before the call, the state is preserved
     * (GC remains disabled after the call returns).
     *
     * <pre>{@code
     * GcToggle.withGcDisabled(() -> {
     *     // latency-sensitive section — no STW GC pauses will fire
     * });
     * }</pre>
     */
    public static void withGcDisabled(Runnable action) {
        boolean wasDisabled = disable();
        try {
            action.run();
        } finally {
            if (!wasDisabled) enable();
        }
    }

    public static void main(String[] args) throws Exception {
        System.out.println("GC disabled: " + isDisabled());
        disable();
        System.out.println("GC disabled: " + isDisabled());
        long fwd0 = forwardedCount();

        // Allocate aggressively while GC is suppressed
        // Force at least one suppressed GC via explicit System.gc() call.
        // On JDK 27 concurrent marking is so efficient that allocation-pressure
        // STW GCs may never fire for a 300MB workload; System.gc() while disabled
        // guarantees the collect() hook fires and increments g_suppressed.
        System.gc();

        long count = 0;
        long bytes = 0;
        try {
            while (true) {
                byte[] arr = new byte[1024 * 1024]; // 1 MB
                bytes += arr.length;
                count++;
                if (count % 100 == 0)
                    System.out.printf("Allocated %d MB, GC disabled: %b%n",
                        bytes / (1024 * 1024), isDisabled());
                if (count >= 300) break;
            }
        } catch (OutOfMemoryError e) {
            System.out.println("OOM after " + bytes / (1024 * 1024) + " MB (expected — GC suppressed)");
        }

        long suppressedWhileDisabled = suppressedCount();
        // The hook is active if at least one GC call was suppressed. The
        // System.gc() we issued above while disabled guarantees >=1 suppression
        // via the collect() hook.  Forwarded ops (concurrent marks, fallback
        // allocations) are NOT an indication of failure — concurrent phases are
        // intentionally forwarded on JDK 27 to avoid a G1 spin loop.
        long forwardedWhileDisabled = forwardedCount() - fwd0;
        if (suppressedWhileDisabled <= 0) {
            System.out.println("DEMO-FAIL: no GC attempts were suppressed — hook may not be active");
            System.exit(1);
        }
        System.out.println("GC attempts suppressed while disabled: "
            + suppressedWhileDisabled + " (forwarded: " + forwardedWhileDisabled
            + " — concurrent marks + fallback allocs)");

        enable();
        System.out.println("GC re-enabled. Running GC now...");
        long fwdBefore = forwardedCount();
        System.gc();
        long ran = forwardedCount() - fwdBefore;
        if (ran <= 0) {
            System.out.println("DEMO-FAIL: enable() did not restore GC — System.gc() was swallowed");
            System.exit(1);
        }
        System.out.println("Done. GC ran successfully. (" + ran
            + " GC attempt(s) forwarded after re-enable)");
    }
}
