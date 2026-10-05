import java.nio.file.Files;
import java.nio.file.Path;

/**
 * dcmd-policy demo, two scenarios selected via program arg (one JVM each):
 *
 *  main  (system_gc=rate-limit:2000,heap_dump=refuse,jfr_start=refuse,thread_dump_to_file=audit)
 *        — rate-limit blocks a repeat GC.run, then the window expires and the
 *          next GC.run is allowed again; heap dump and JFR.start are refused;
 *          Thread.dump_to_file is audited and still writes its file.
 *
 *  jfr   (thread_dump=refuse,jfr_start=rate-limit:60000)
 *        — Thread.print is refused; JFR lifecycle: first JFR.start allowed,
 *          repeat inside the window blocked, unconfigured JFR.stop flows through.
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

    private static boolean check(boolean cond, String label) {
        System.out.println((cond ? "ok   " : "FAIL ") + label);
        return cond;
    }

    private static boolean scenarioMain() throws Exception {
        Path hprof = Path.of("/tmp/dcmd-policy-demo.hprof");
        Path threads = Path.of("/tmp/dcmd-policy-demo-threads.txt");
        Files.deleteIfExists(hprof);
        Files.deleteIfExists(threads);

        boolean ok = true;

        // rate-limit window: two rapid GC.run, then one after the 2000 ms window
        jcmd("GC.run");
        jcmd("GC.run");
        Thread.sleep(2600);
        jcmd("GC.run");

        jcmd("GC.heap_dump", hprof.toString());
        Thread.sleep(1000);
        ok &= check(!Files.exists(hprof), "refused GC.heap_dump wrote no file");

        jcmd("JFR.start");

        jcmd("Thread.dump_to_file", threads.toString());
        Thread.sleep(500);
        ok &= check(Files.exists(threads), "audited Thread.dump_to_file wrote its file");

        String summary = policySummary();
        System.out.println(summary);
        ok &= check(summary.contains("system_gc=2/1"), "GC.run allowed,blocked,allowed again");
        ok &= check(summary.contains("heap_dump=0/1"), "heap_dump refused");
        ok &= check(summary.contains("jfr_start=0/1"), "jfr_start refused");
        ok &= check(summary.contains("thread_dump_to_file=1/0"), "thread_dump_to_file audited");
        ok &= check(summary.contains("allowed=3 blocked=3"), "totals");
        return ok;
    }

    private static boolean scenarioJfr() throws Exception {
        boolean ok = true;

        jcmd("Thread.print");
        jcmd("Thread.print");

        // Without filename=, a disk recording pre-creates a 0-byte
        // "hotspot-pid-<pid>-*.jfr" in the CWD at start time — keep the repo clean.
        jcmd("JFR.start", "name=dcmdPolicyDemo", "settings=default", "duration=5s",
             "filename=/tmp/dcmd-policy-demo-rec.jfr");
        jcmd("JFR.start", "name=dcmdPolicyDemo2", "settings=default", "duration=5s",
             "filename=/tmp/dcmd-policy-demo-rec2.jfr");

        String recs = jcmd("JFR.check");
        System.out.println("JFR.check reply: " + (recs.isEmpty() ? "<empty>" : recs));
        ok &= check(recs.contains("dcmdPolicyDemo"), "first JFR.start created a recording");
        ok &= check(!recs.contains("dcmdPolicyDemo2"), "second JFR.start inside window blocked");

        // JFR.stop without a filename parameter dumps the recording to
        // "hotspot-pid-<pid>-id-<id>-<ts>.jfr" in the CWD — always pass /tmp so
        // test runs never deposit artifacts in the repo directory.
        Path jfrDump = Path.of("/tmp/dcmd-policy-demo.jfr");
        Files.deleteIfExists(jfrDump);
        jcmd("JFR.stop", "name=dcmdPolicyDemo", "filename=" + jfrDump); // unconfigured command — must flow through
        Files.deleteIfExists(jfrDump);

        String summary = policySummary();
        System.out.println(summary);
        // JFR's 'default' settings enable the periodic jdk.ThreadDump event, so a running
        // recording issues INTERNAL Thread.print dcmds which our policy refuses as well.
        long tdBlocked = Long.parseLong(
                summary.replaceAll(".*thread_dump=0/(\\d+).*", "$1"));
        long totalBlocked = Long.parseLong(summary.replaceAll(".*blocked=(\\d+).*$", "$1"));
        ok &= check(tdBlocked >= 2, "Thread.print refused (>=2: operator x2 + JFR-internal)");
        ok &= check(summary.contains("jfr_start=1/1"), "JFR.start allowed once, blocked once");
        ok &= check(summary.contains("allowed=1 blocked="), "totals present");
        ok &= check(totalBlocked >= 3, "blocked total covers operator + internal requests");
        return ok;
    }

    public static void main(String[] args) throws Exception {
        String scenario = args.length > 0 ? args[0] : "main";
        System.out.println("dcmd-policy demo — scenario " + scenario);
        boolean ok = switch (scenario) {
            case "main" -> scenarioMain();
            case "jfr" -> scenarioJfr();
            default -> throw new IllegalArgumentException("unknown scenario: " + scenario);
        };
        System.out.println();
        System.out.println(ok ? "DEMO-PASS" : "DEMO-FAIL");
        if (!ok) System.exit(1);
    }
}
