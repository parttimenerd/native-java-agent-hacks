/**
 * thread-dump-annotator demo: request `jcmd Thread.print` twice against our
 * own JVM and verify that
 *   (a) the stock dump format is untouched (contains thread entries), and
 *   (b) the agent observed both requests (audit counters via native bridge),
 *       with the audit lines visible on this process's stderr.
 */
public class Demo {

    static native long dumpRequests();
    static native long totalLatencyMs();
    static native long maxLatencyMs();

    private static String threadDump() throws Exception {
        long pid = ProcessHandle.current().pid();
        String jcmd = System.getProperty("java.home") + "/bin/jcmd";
        Process p = new ProcessBuilder(jcmd, Long.toString(pid), "Thread.print")
                        .redirectErrorStream(true).start();
        String dump = new String(p.getInputStream().readAllBytes());
        int rc = p.waitFor();
        if (rc != 0)
            throw new IllegalStateException("jcmd failed rc=" + rc + ": " + dump);
        return dump;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("thread-dump-annotator demo");

        if (dumpRequests() != 0)
            throw new IllegalStateException("expected 0 dumps before any jcmd");

        String dump1 = threadDump();
        String dump2 = threadDump();

        boolean stockIntact = dump1.contains("\"main\"")
                           && dump1.contains("java.lang.Thread.State")
                           && dump2.contains("\"main\"");
        long requests = dumpRequests();
        long totalMs  = totalLatencyMs();
        long maxMs    = maxLatencyMs();

        System.out.println("jcmd dump #1 bytes: " + dump1.length());
        System.out.println("jcmd dump #2 bytes: " + dump2.length());
        System.out.println("stock thread entries present: " + stockIntact);
        System.out.println("agent-observed dump requests: " + requests);
        System.out.println("agent-measured latency: total=" + totalMs
                           + "ms max=" + maxMs + "ms");
        System.out.println("(audit lines with ctx= are on this process's stderr)");

        boolean pass = stockIntact && requests == 2;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}