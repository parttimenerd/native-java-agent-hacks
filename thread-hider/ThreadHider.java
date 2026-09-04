import java.util.Map;

/**
 * ThreadHider — Java API for the thread_hider JVMTI agent.
 *
 * The agent must be loaded with:
 *   -agentpath:/path/to/libthread_hider.dylib
 *
 * Calling hideCurrentThread() makes the calling thread invisible to:
 *   - Thread.getAllStackTraces()
 *   - JVMTI GetAllThreads / GetAllStackTraces
 *   - JConsole, VisualVM, JFR thread lists
 *   - jstack / kill -3 thread dumps
 */
public class ThreadHider {
    /** Hide the calling thread from all external thread visibility APIs. */
    public static native void hideCurrentThread();

    /** Make the calling thread visible again. */
    public static native void showCurrentThread();

    /** Returns true if the calling thread is currently hidden. */
    public static native boolean isHidden();

    public static void main(String[] args) throws Exception {
        System.out.println("=== ThreadHider demo ===");
        System.out.println("Threads before hiding: " + Thread.getAllStackTraces().size());

        System.out.println("Current thread: " + Thread.currentThread().getName());
        System.out.println("Is hidden: " + isHidden());

        hideCurrentThread();
        System.out.println("After hideCurrentThread():");
        System.out.println("  isHidden() = " + isHidden());

        // Check getAllStackTraces — main thread should be absent
        Map<Thread, StackTraceElement[]> traces = Thread.getAllStackTraces();
        boolean mainVisible = traces.keySet().stream()
            .anyMatch(t -> t.getName().equals("main"));
        System.out.println("  main thread in getAllStackTraces: " + mainVisible
            + " (expected: false)");
        System.out.println("  Visible thread count: " + traces.size());

        // Print which threads ARE visible
        System.out.println("  Visible threads:");
        for (Thread t : traces.keySet())
            System.out.println("    " + t.getName());

        showCurrentThread();
        System.out.println("After showCurrentThread():");
        System.out.println("  isHidden() = " + isHidden());

        Map<Thread, StackTraceElement[]> traces2 = Thread.getAllStackTraces();
        boolean mainVisible2 = traces2.keySet().stream()
            .anyMatch(t -> t.getName().equals("main"));
        System.out.println("  main thread in getAllStackTraces: " + mainVisible2
            + " (expected: true)");
        System.out.println("  Visible thread count: " + traces2.size());

        System.out.println("=== Done ===");
    }
}
