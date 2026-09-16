import java.nio.file.Files;
import java.nio.file.Path;

/**
 * heap-dump-policy-guard demo: ask jcmd to write a heap dump for this JVM,
 * then prove the agent observed and refused the request and the HPROF file was
 * not created.
 */
public class Demo {

    static native long blockedRequests();

    private static void requestHeapDump(Path out) throws Exception {
        long pid = ProcessHandle.current().pid();
        String jcmd = System.getProperty("java.home") + "/bin/jcmd";
        Process p = new ProcessBuilder(jcmd, Long.toString(pid), "GC.heap_dump", out.toString())
                        .redirectErrorStream(true).start();
        String reply = new String(p.getInputStream().readAllBytes());
        int rc = p.waitFor();
        if (rc != 0)
            throw new IllegalStateException("jcmd GC.heap_dump failed rc=" + rc + ": " + reply);
        System.out.println("jcmd GC.heap_dump executed (reply: "
                           + (reply.isBlank() ? "<empty>" : reply.strip()) + ")");
    }

    public static void main(String[] args) throws Exception {
        System.out.println("heap-dump-policy-guard demo");

        Path out = Path.of("/tmp/heap-dump-policy-guard.hprof");
        Files.deleteIfExists(out);

        requestHeapDump(out);
        Thread.sleep(1000);

        long blocked = blockedRequests();
        boolean exists = Files.exists(out);

        System.out.println("guard-observed refused GC.heap_dump requests: " + blocked);
        System.out.println("output file exists after request: " + exists);

        boolean pass = blocked == 1 && !exists;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}