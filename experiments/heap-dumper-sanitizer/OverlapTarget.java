import java.time.Duration;
import java.lang.management.ManagementFactory;
import java.nio.file.Files;
import java.nio.file.Path;

import com.sun.management.HotSpotDiagnosticMXBean;

public class OverlapTarget {
    private static volatile Object keep;

    private static HotSpotDiagnosticMXBean hotspotMxBean() {
        return ManagementFactory.getPlatformMXBean(HotSpotDiagnosticMXBean.class);
    }

    public static void main(String[] args) throws Exception {
        int megs = args.length > 0 ? Integer.parseInt(args[0]) : 384;
        Path triggerPath = args.length > 1 ? Path.of(args[1]) : null;
        Path mxDumpPath = args.length > 2 ? Path.of(args[2]) : null;
        int chunks = Math.max(1, megs / 8);

        byte[][] payload = new byte[chunks][];
        long[][] ids = new long[chunks][];
        for (int i = 0; i < chunks; i++) {
            payload[i] = new byte[8 * 1024 * 1024];
            ids[i] = new long[128 * 1024];
            payload[i][0] = (byte)i;
            ids[i][0] = 0x0102030405060708L;
            ids[i][1] = 0x1122334455667788L;
        }

        keep = new Object[] {payload, ids};
        System.out.println("OVERLAP-TARGET pid=" + ProcessHandle.current().pid()
                + " megs=" + megs + " chunks=" + chunks);
        System.out.flush();

        Thread mxThread = null;
        if (triggerPath != null && mxDumpPath != null) {
            Files.deleteIfExists(triggerPath);
            Files.deleteIfExists(mxDumpPath);
            mxThread = new Thread(() -> {
                try {
                    long deadline = System.nanoTime() + Duration.ofSeconds(30).toNanos();
                    while (!Files.exists(triggerPath) && System.nanoTime() < deadline) {
                        Thread.sleep(25L);
                    }
                    if (!Files.exists(triggerPath)) {
                        System.out.println("OVERLAP-TARGET-MXBEAN timeout");
                        System.out.flush();
                        return;
                    }
                    hotspotMxBean().dumpHeap(mxDumpPath.toString(), true);
                    System.out.println("OVERLAP-TARGET-MXBEAN success path=" + mxDumpPath);
                    System.out.flush();
                } catch (Exception ex) {
                    System.out.println("OVERLAP-TARGET-MXBEAN failure="
                            + ex.getClass().getSimpleName() + ": " + ex.getMessage());
                    System.out.flush();
                }
            }, "overlap-mxbean-dumper");
            mxThread.start();
        }

        Thread.sleep(Duration.ofSeconds(90).toMillis());

        if (mxThread != null) {
            mxThread.join(Duration.ofSeconds(1).toMillis());
        }

        if (keep == null) {
            throw new IllegalStateException("overlap target unexpectedly cleared");
        }
    }
}