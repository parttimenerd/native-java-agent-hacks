import java.util.ArrayList;
import java.util.List;

/**
 * Regression demo: suppression must never starve the JVM.
 *
 * With GC suppressed we keep allocating past the point where the agent's
 * fallback region allocation can no longer satisfy the request (heap full
 * under -Xmx96m).  From that point on the agent must forward the collection
 * op to the real G1 implementation — the JVM may then OOM (the junk list
 * holds everything) but only *after* real GCs ran.
 *
 * Asserts from Java via the agent's counters:
 *   suppressed &gt; 0  → ops were intercepted while suppression was active
 *   forwarded  &gt; 0  → once the heap was truly full the real GC ran
 *   OOM caught       → nothing exploded, JVM stayed alive to the end
 */
public class GcToggleOverflow {
    public static void main(String[] args) {
        GcToggle.disable();
        // Force at least one suppression before the heap fills: System.gc()
        // while disabled goes through the collect() hook and always suppresses.
        System.gc();
        long fwd0 = GcToggle.forwardedCount();

        List<byte[]> junk = new ArrayList<>();
        boolean oomCaught = false;
        try {
            for (;;) {
                junk.add(new byte[1024 * 1024]); // 1 MB, all strongly held
            }
        } catch (OutOfMemoryError oom) {
            oomCaught = true;
        }

        // Snapshot the counters first: plain native calls returning longs —
        // no heap needed (the heap is still full at this point).
        long suppressed = GcToggle.suppressedCount();
        long forwarded = GcToggle.forwardedCount() - fwd0;

        // Re-enable GC and free space *before* touching anything that
        // allocates (printf/Formatter would OOM on the exhausted heap).
        junk = null;
        GcToggle.enable();
        System.gc();

        System.out.printf("suppressed=%d forwarded=%d oom=%s%n",
                suppressed, forwarded, oomCaught);

        if (suppressed <= 0) {
            System.out.println("OVERFLOW-FAIL: no GC ops were suppressed — hook inactive");
            System.exit(1);
        }
        if (forwarded <= 0) {
            System.out.println("OVERFLOW-FAIL: heap overflow never reached the real GC "
                + "— suppression would have starved the JVM");
            System.exit(1);
        }
        if (!oomCaught) {
            System.out.println("OVERFLOW-FAIL: expected OutOfMemoryError was never thrown");
            System.exit(1);
        }
        System.out.println("OVERFLOW-PASS");
    }
}
