import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

/**
 * heap-dump-redactor demo: ask jcmd to write a heap dump, then prove the agent
 * suppressed the real dump and emitted a sanitized placeholder artifact.
 */
public class Demo {

    static native long redactedRequests();

    private static void requestHeapDump(Path out) throws Exception {
        long pid = ProcessHandle.current().pid();
        String jcmd = System.getProperty("java.home") + "/bin/jcmd";
        Process p = new ProcessBuilder(jcmd, Long.toString(pid), "GC.heap_dump", out.toString())
                .redirectErrorStream(true)
                .start();
        String reply = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        int rc = p.waitFor();
        if (rc != 0) {
            throw new IllegalStateException("jcmd GC.heap_dump failed rc=" + rc + ": " + reply);
        }
        System.out.println("jcmd GC.heap_dump executed (reply: "
                + (reply.isBlank() ? "<empty>" : reply.strip()) + ")");
    }

    public static void main(String[] args) throws Exception {
        System.out.println("heap-dump-redactor demo");

        Path requested = Path.of("/tmp/heap-dump-redactor-requested.hprof");
        Path redacted = Path.of("/tmp/redacted_heap.hprof");
        Files.deleteIfExists(requested);
        Files.deleteIfExists(redacted);

        requestHeapDump(requested);
        Thread.sleep(1000);

        long count = redactedRequests();
        boolean requestedExists = Files.exists(requested);
        boolean redactedExists = Files.exists(redacted);
        byte[] bytes = redactedExists ? Files.readAllBytes(redacted) : new byte[0];
        String text = new String(bytes, StandardCharsets.ISO_8859_1);
        boolean hasMagic = text.startsWith("JAVA PROFILE 1.0.2\0");
        boolean hasNote = text.contains("REDACTED HEAP DUMP PLACEHOLDER");

        System.out.println("HEAP-DUMP-REDACTOR redacted=" + count
                + " requestedExists=" + requestedExists
                + " redactedExists=" + redactedExists
                + " hasMagic=" + hasMagic
                + " hasNote=" + hasNote);

        boolean pass = count == 1 && !requestedExists && redactedExists && hasMagic && hasNote;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}