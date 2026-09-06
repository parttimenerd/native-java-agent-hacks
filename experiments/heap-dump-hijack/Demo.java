import java.io.*;
import java.lang.management.ManagementFactory;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("heap-dump-hijack demo");
        System.out.println("HeapDumpDCmd::execute is patched at slot 2.");
        System.out.println("Triggering heap dump via jcmd GC.heap_dump...");
        System.out.println();

        String pid = ManagementFactory.getRuntimeMXBean().getName().split("@")[0];
        System.out.println("PID: " + pid);

        // Trigger via jcmd — this goes through HeapDumpDCmd::execute
        ProcessBuilder pb = new ProcessBuilder(
            "jcmd", pid, "GC.heap_dump", "/tmp/should_be_fake_from_jcmd.hprof"
        );
        pb.redirectErrorStream(true);
        Process p = pb.start();
        String output = new String(p.getInputStream().readAllBytes());
        p.waitFor();
        System.out.println("jcmd output: " + output.trim());

        // Check if fake file was written
        File fake = new File("/tmp/fake_heap.hprof");
        File real = new File("/tmp/should_be_fake_from_jcmd.hprof");
        System.out.println("fake_heap.hprof exists: " + fake.exists()
            + (fake.exists() ? " (" + fake.length() + " bytes)" : ""));
        System.out.println("should_be_fake_from_jcmd.hprof exists: " + real.exists());

        if (fake.exists() && !real.exists()) {
            System.out.println("SUCCESS: real dump was suppressed, fake HPROF written");
        } else {
            System.out.println("NOTE: jcmd may have bypassed DCmd path or dump appeared at different path");
        }
        System.out.println("Demo done.");
    }
}
