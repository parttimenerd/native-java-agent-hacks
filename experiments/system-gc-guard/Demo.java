import java.lang.management.GarbageCollectorMXBean;
import java.lang.management.ManagementFactory;

/**
 * system-gc-guard demo: ask an operator tool (jcmd) for an explicit GC
 * against our own JVM and prove that the guard vtable patch makes it a
 * silent no-op — the collected-count observations must not change even
 * though jcmd reports success.
 */
public class Demo {

    static native long blockedRequests();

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
        if (rc != 0)
            throw new IllegalStateException("jcmd GC.run failed rc=" + rc + ": " + reply);
        System.out.println("jcmd GC.run executed (reply: "
                           + (reply.isBlank() ? "<empty>" : reply.strip()) + ")");
    }

    public static void main(String[] args) throws Exception {
        System.out.println("system-gc-guard demo");

        long before = gcCounts();
        requestGC();
        Thread.sleep(2000);
        long after  = gcCounts();
        long blocked = blockedRequests();

        System.out.println("GC collections before request: " + before);
        System.out.println("GC collections after request:  " + after);
        System.out.println("guard-observed refused GC.run requests: " + blocked);

        boolean pass = blocked == 1 && after == before;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS (explicit GC silently refused, zero collections ran)"
                                : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}