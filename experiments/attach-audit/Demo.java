import java.nio.file.Files;
import java.nio.file.Path;

public class Demo {
    private static native String auditSummary();

    private static String runJcmd(String... args) throws Exception {
        String[] cmd = new String[args.length + 2];
        cmd[0] = System.getProperty("java.home") + "/bin/jcmd";
        cmd[1] = Long.toString(ProcessHandle.current().pid());
        System.arraycopy(args, 0, cmd, 2, args.length);
        Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
        String out = new String(p.getInputStream().readAllBytes());
        int code = p.waitFor();
        if (code != 0) throw new IllegalStateException("jcmd failed: " + out);
        return out;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("attach-audit demo");

        Path dumpPath = Path.of("/tmp/attach-audit.jfr");
        Files.deleteIfExists(dumpPath);

        String threadPrint = runJcmd("Thread.print");
        String jfrStart = runJcmd("JFR.start", "name=attachAuditDemo", "settings=default", "duration=1s", "filename=" + dumpPath);
        Thread.sleep(1500L);
        String jfrStop = runJcmd("JFR.stop", "name=attachAuditDemo");

        String summary = auditSummary();
        long dumpSize = Files.exists(dumpPath) ? Files.size(dumpPath) : -1L;
        boolean pass = threadPrint.contains("Full thread dump")
                && jfrStart.contains("Started recording")
                && summary.contains("threadPrint=3")
                && summary.contains("jfrStart=1")
                && summary.contains("jfrStop=1")
                && summary.contains("internal=2")
                && summary.contains("attach=3")
                && summary.contains("total=5")
                && Files.exists(dumpPath)
                && dumpSize > 0;

        System.out.println("threadPrint reply:\n" + threadPrint);
        System.out.println("jfrStart reply:\n" + jfrStart);
        System.out.println("jfrStop reply:\n" + jfrStop);
        System.out.println(summary);
        System.out.println("JFR file exists=" + Files.exists(dumpPath));
        System.out.println("JFR file size=" + dumpSize);
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}