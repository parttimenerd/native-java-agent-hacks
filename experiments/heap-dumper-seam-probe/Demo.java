import java.nio.file.Files;
import java.nio.file.Path;

public class Demo {
    static native long probeCalls();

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
        System.out.println("heap-dumper-seam-probe demo");

        Path out = Path.of("/tmp/heap-dumper-seam-probe-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Files.deleteIfExists(out);

        String reply = runJcmd("GC.heap_dump", out.toString());
        Thread.sleep(1000L);

        long calls = probeCalls();
        boolean exists = Files.exists(out);
        long size = exists ? Files.size(out) : -1L;

        boolean pass = reply.contains("Heap dump file created")
                && calls == 1
                && exists
                && size > 0;

        System.out.println("jcmd reply:\n" + reply);
        System.out.println("HEAP-DUMPER-SEAM-PROBE calls=" + calls
                + " exists=" + exists
                + " size=" + size);
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);

        Files.deleteIfExists(out);
    }
}