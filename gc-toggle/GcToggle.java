/**
 * Java API for the gc-toggle JVMTI agent.
 *
 * Load the agent first:
 *   -agentpath:/path/to/libgc_toggle.dylib
 *
 * Then call GcToggle.disable() / GcToggle.enable() from any thread.
 * While disabled, G1 young-generation evacuation pauses and all other
 * GC cycles are suppressed. Use only during sections that allocate little;
 * the heap will fill and you will get OOM if it runs out of regions.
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
