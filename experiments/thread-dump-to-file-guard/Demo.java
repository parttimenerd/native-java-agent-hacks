import java.nio.file.Files;
import java.nio.file.Path;

/**
 * thread-dump-to-file-guard demo: ask jcmd to write a thread dump to a file
 * for this JVM, then prove the agent observed and refused the request and the
 * output file was not created.
 */
public class Demo {

    static native long blockedRequests();

    private static void requestThreadDumpToFile(Path out) throws Exception {
        long pid = ProcessHandle.current().pid();
        String jcmd = System.getProperty("java.home") + "/bin/jcmd";
        Process p = new ProcessBuilder(jcmd, Long.toString(pid),
                                       "Thread.dump_to_file", "-format=text", out.toString())
                        .redirectErrorStream(true).start();
        String reply = new String(p.getInputStream().readAllBytes());
        int rc = p.waitFor();
        if (rc != 0)
            throw new IllegalStateException("jcmd Thread.dump_to_file failed rc=" + rc + ": " + reply);
        System.out.println("jcmd Thread.dump_to_file executed (reply: "
                           + (reply.isBlank() ? "<empty>" : reply.strip()) + ")");
    }

    public static void main(String[] args) throws Exception {
        System.out.println("thread-dump-to-file-guard demo");

        Path out = Path.of("/tmp/thread-dump-to-file-guard.txt");
        Files.deleteIfExists(out);

        requestThreadDumpToFile(out);
        Thread.sleep(1000);

        long blocked = blockedRequests();
        boolean exists = Files.exists(out);

        System.out.println("guard-observed refused Thread.dump_to_file requests: " + blocked);
        System.out.println("output file exists after request: " + exists);

        boolean pass = blocked == 1 && !exists;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}