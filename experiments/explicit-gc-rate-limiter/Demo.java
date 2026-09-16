import java.lang.management.GarbageCollectorMXBean;
import java.lang.management.ManagementFactory;

/**
 * explicit-gc-rate-limiter demo: issue multiple `jcmd GC.run` requests against
 * this JVM and prove only one is allowed during the cooldown window.
 */
public class Demo {

    static native long allowedRequests();
    static native long blockedRequests();
    static native long cooldownMillis();

    private static long gcCounts() {
        long sum = 0;
        for (GarbageCollectorMXBean gc : ManagementFactory.getGarbageCollectorMXBeans()) {
            long c = gc.getCollectionCount();
            if (c > 0) sum += c;
        }
        return sum;
    }

    private static void requestGC() throws Exception {
        long pid = ProcessHandle.current().pid();
        String jcmd = System.getProperty("java.home") + "/bin/jcmd";
        Process p = new ProcessBuilder(jcmd, Long.toString(pid), "GC.run")
                .redirectErrorStream(true).start();
        String reply = new String(p.getInputStream().readAllBytes());
        int rc = p.waitFor();
        if (rc != 0) {
            throw new IllegalStateException("jcmd GC.run failed rc=" + rc + ": " + reply);
        }
        System.out.println("jcmd GC.run executed (reply: "
                + (reply.isBlank() ? "<empty>" : reply.strip()) + ")");
    }

    public static void main(String[] args) throws Exception {
        System.out.println("explicit-gc-rate-limiter demo");
        long cooldown = cooldownMillis();
        System.out.println("configured cooldownMillis=" + cooldown);

        long before = gcCounts();
        requestGC();
        Thread.sleep(1200);
        requestGC();
        Thread.sleep(1500);
        long after = gcCounts();

        long allowed = allowedRequests();
        long blocked = blockedRequests();

        System.out.println("GC collections before requests: " + before);
        System.out.println("GC collections after requests:  " + after);
        System.out.println("RATE-LIMITER allowed=" + allowed + " blocked=" + blocked);

        boolean pass = allowed == 1 && blocked == 1 && (after - before) == 1;
        System.out.println();
        System.out.println(pass
                ? "DEMO-PASS (first explicit GC allowed, second suppressed inside cooldown)"
                : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}