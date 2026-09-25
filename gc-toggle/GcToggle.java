/**
 * Java API for the gc-toggle JVMTI agent.
 *
 * Load the agent first:
 *   -agentpath:/path/to/libgc_toggle.dylib
 *
 * Then call GcToggle.disable() / GcToggle.enable() from any thread.
 * While disabled, GC cycles are intercepted and satisfied by a direct
 * fallback region allocation instead of a collection. Once the heap is
 * genuinely exhausted (no fallback region left), the collection is forwarded
 * to the real G1 implementation — suppression never strands the JVM short of
 * its true OOM line: collections eventually run, then OOM surfaces normally.
 */
public class GcToggle {
    /** Suppress all G1 GC pauses. Returns true if already disabled. */
    public static native boolean disable();

    /** Re-enable G1 GC pauses. Returns true if already enabled. */
    public static native boolean enable();

    /** Returns true when GC is currently suppressed. */
    public static native boolean isDisabled();

    /** GC attempts swallowed by the agent so far. */
    public static native long suppressedCount();

    /** GC attempts forwarded to the real JVM implementation so far. */
    public static native long forwardedCount();

    public static void main(String[] args) throws Exception {
        System.out.println("GC disabled: " + isDisabled());
        disable();
        System.out.println("GC disabled: " + isDisabled());
        long fwd0 = forwardedCount();

        // Allocate aggressively while GC is suppressed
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
        // Invariant requires heap headroom: with -Xmx >= 4x the allocation
        // volume the fallback region allocator never runs dry, so NOTHING may
        // be forwarded while disabled.  With little headroom the fallback
        // intentionally forwards once the heap is full (see GcToggleOverflow),
        // so small-heap runs cannot hold this invariant to zero.
        long forwardedWhileDisabled = forwardedCount() - fwd0;
        if (forwardedWhileDisabled != 0) {
            System.out.println("DEMO-FAIL: " + forwardedWhileDisabled
                + " GC attempt(s) reached the real implementation while disabled");
            System.exit(1);
        }
        if (suppressedWhileDisabled <= 0) {
            System.out.println("DEMO-FAIL: no GC attempts were suppressed — hook may not be active");
            System.exit(1);
        }
        System.out.println("GC attempts suppressed while disabled: "
            + suppressedWhileDisabled + " (forwarded: 0 — correct)");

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
