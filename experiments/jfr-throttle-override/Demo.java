import jdk.jfr.Recording;
import jdk.jfr.consumer.RecordingFile;
import java.nio.file.Files;
import java.nio.file.Path;

/**
 * jfr-throttle-override demo: record jdk.ObjectAllocationSample with an
 * explicit throttle of 100 events/s while allocating 64 KiB arrays (each one
 * is a sampling candidate) for one second, then count the recorded samples.
 *
 * Without the agent JFR keeps roughly the throttle budget (~100). With the
 * agent every window is pinned to 1M samples, so far more survive.
 *
 * Prints "ALLOC-SAMPLES=<n> budget=<b>" and DEMO-PASS when n > 3 * budget.
 * Pass "--no-assert" to only print the count (used for the no-agent baseline).
 */
public class Demo {
    static final int THROTTLE_PER_SEC = 100;
    static final long DURATION_MS = 1000;
    static volatile Object sink;

    public static void main(String[] args) throws Exception {
        boolean assertOverride = !(args.length > 0 && args[0].equals("--no-assert"));
        System.out.println("jfr-throttle-override demo: throttle=" + THROTTLE_PER_SEC
                + "/s on jdk.ObjectAllocationSample, allocating for " + DURATION_MS + " ms");

        long samples;
        try (Recording rec = new Recording()) {
            rec.enable("jdk.ObjectAllocationSample").with("throttle", THROTTLE_PER_SEC + "/s");
            rec.start();
            long deadline = System.currentTimeMillis() + DURATION_MS;
            while (System.currentTimeMillis() < deadline) {
                sink = new byte[64 * 1024]; // outside-TLAB allocation -> sample candidate
            }
            rec.stop();

            Path jfr = Files.createTempFile("demo-throttle-", ".jfr");
            try {
                rec.dump(jfr);
                samples = countEvents(jfr, "jdk.ObjectAllocationSample");
            } finally {
                Files.deleteIfExists(jfr);
            }
        }

        long budget = THROTTLE_PER_SEC * DURATION_MS / 1000;
        System.out.println("ALLOC-SAMPLES=" + samples + " budget=" + budget);
        if (assertOverride) {
            boolean pass = samples > 3 * budget;
            System.out.println(pass ? "DEMO-PASS (throttle overridden)" : "DEMO-FAIL (throttle still active)");
            if (!pass) System.exit(1);
        }
        System.out.println("Demo done.");
    }

    static long countEvents(Path jfr, String name) throws Exception {
        long n = 0;
        try (RecordingFile rf = new RecordingFile(jfr)) {
            while (rf.hasMoreEvents()) {
                if (rf.readEvent().getEventType().getName().equals(name)) n++;
            }
        }
        return n;
    }
}
