import java.nio.file.Files;
import java.nio.file.Path;

/**
 * dcmd-policy demo: drive four policies in one JVM and verify each counter.
 * Agent options (set by the Makefile):
 *   system_gc=rate-limit:4000,heap_dump=refuse,jfr_start=refuse,thread_dump_to_file=audit
 */
public class Demo {

    static native String policySummary();

    private static String jcmd(String... cmd) throws Exception {
        long pid = ProcessHandle.current().pid();
        String tool = System.getProperty("java.home") + "/bin/jcmd";
        String[] full = new String[cmd.length + 2];
        full[0] = tool;
        full[1] = Long.toString(pid);
        System.arraycopy(cmd, 0, full, 2, cmd.length);
        Process p = new ProcessBuilder(full).redirectErrorStream(true).start();
        String reply = new String(p.getInputStream().readAllBytes());
        p.waitFor();
        return reply.strip();
    }

    public static void main(String[] args) throws Exception {
        System.out.println("dcmd-policy demo");

        Path hprof = Path.of("/tmp/dcmd-policy-demo.hprof");
        Path threads = Path.of("/tmp/dcmd-policy-demo-threads.txt");
        Files.deleteIfExists(hprof);
        Files.deleteIfExists(threads);

        boolean ok = true;

        // 1) rate-limit: two GC.run calls inside a 4000 ms window → 1 allowed, 1 blocked
        jcmd("GC.run");
        jcmd("GC.run");

        // 2) refuse: GC.heap_dump must not produce the file
        jcmd("GC.heap_dump", hprof.toString());
        Thread.sleep(1000);
        boolean hprofExists = Files.exists(hprof);
        System.out.println("heap dump file exists after refused request: " + hprofExists);
        if (hprofExists) ok = false;

        // 3) refuse: JFR.start must not start a recording
        jcmd("JFR.start");

        // 4) audit: Thread.dump_to_file still produces the file
        jcmd("Thread.dump_to_file", threads.toString());
        Thread.sleep(500);
        boolean threadsExists = Files.exists(threads);
        System.out.println("thread dump file exists after audited request: " + threadsExists);
        if (!threadsExists) ok = false;

        // delay-then-summary: jcmd calls are async across the socket barrier
        Thread.sleep(500);
        String summary = policySummary();
        System.out.println(summary);
        Thread.sleep(3000); // let the rate-limit window expire (no further calls)

        boolean expect = summary.contains("system_gc=1/1")
                && summary.contains("heap_dump=0/1")
                && summary.contains("jfr_start=0/1")
                && summary.contains("thread_dump_to_file=1/0")
                && summary.contains("allowed=2 blocked=3");
        if (!expect) ok = false;

        System.out.println();
        System.out.println(ok ? "DEMO-PASS" : "DEMO-FAIL");
        if (!ok) System.exit(1);
    }
}
