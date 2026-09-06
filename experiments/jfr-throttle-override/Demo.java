import jdk.jfr.*;
import jdk.jfr.consumer.*;
import java.nio.file.*;
import java.time.Duration;
import java.util.concurrent.CountDownLatch;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("jfr-throttle-override demo");
        System.out.println("Patches JfrEventThrottler::next_window_params (slot 3)");
        System.out.println("Every JFR adaptive-sampling window boundary is intercepted.");
        System.out.println("The agent pins all throttled events to max rate (1M/ms window).");
        System.out.println();
        System.out.println("NOTE: The key observable is window boundary intercepts in stderr.");
        System.out.println("      The JfrEventThrottler fires for events like ObjectAllocationSample.");
        System.out.println("      Each window #N log proves the throttler was intercepted.");
        System.out.println();

        // jdk.ObjectAllocationSample is a throttled event (150/sec default)
        // Run with a busy thread and record, then show that window boundaries were intercepted
        try (Recording rec = new Recording()) {
            rec.enable("jdk.ObjectAllocationSample").withThreshold(Duration.ZERO);
            rec.enable("jdk.ExecutionSample").withPeriod(Duration.ofMillis(10));
            rec.start();

            System.out.println("JFR recording started. Running a busy loop for 500ms...");

            // Busy work to generate JFR events
            CountDownLatch done = new CountDownLatch(1);
            Thread worker = new Thread(() -> {
                long sum = 0;
                long deadline = System.currentTimeMillis() + 500;
                while (System.currentTimeMillis() < deadline) {
                    for (int i = 0; i < 1000; i++) sum += i;
                    // allocate to potentially trigger ObjectAllocationSample
                    byte[] b = new byte[256];
                    sum += b.length;
                }
                System.out.println("  Worker computed sum=" + sum);
                done.countDown();
            }, "demo-worker");
            worker.start();
            done.await();

            rec.stop();
            Path jfrFile = Files.createTempFile("demo-throttle-", ".jfr");
            rec.dump(jfrFile);

            long cpuSamples = 0;
            long allocSamples = 0;
            try (RecordingFile rf = new RecordingFile(jfrFile)) {
                while (rf.hasMoreEvents()) {
                    RecordedEvent e = rf.readEvent();
                    String name = e.getEventType().getName();
                    if (name.equals("jdk.ExecutionSample")) cpuSamples++;
                    else if (name.equals("jdk.ObjectAllocationSample")) allocSamples++;
                }
            }
            Files.deleteIfExists(jfrFile);

            System.out.println("jdk.ExecutionSample events: " + cpuSamples + " (period-based, not throttled)");
            System.out.println("jdk.ObjectAllocationSample events: " + allocSamples + " (throttled)");
        }

        System.out.println();
        System.out.println("The window boundary intercepts in stderr prove the throttler was patched.");
        System.out.println("In a real use case you could suppress the throttle to capture 100% of events.");
        System.out.println("Demo done.");
    }
}
