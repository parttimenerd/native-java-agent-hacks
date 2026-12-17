import com.sun.management.HotSpotDiagnosticMXBean;

import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.lang.management.ManagementFactory;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicLong;
import java.util.zip.GZIPInputStream;

/**
 * Takes heap dumps the usual ways while fork-heap-dumper is loaded and checks
 * that each file appears complete, while a mutator thread measures the
 * longest stall the application sees.
 *
 *   java -agentpath:build/libfork_heap_dumper.dylib -cp build Demo [objects]
 *
 * Scenarios: MXBean dumpHeap(live=true) (the GC before the dump is skipped in
 * the child), jcmd GC.heap_dump -gz=1 -parallel=4, jcmd GC.heap_dump -all,
 * jmap -dump.
 */
public class Demo {
    static final String MARKER = "fork-heap-dumper-marker-" + 0xC0FFEE;
    static volatile Object sink;
    static final List<Object> live = new ArrayList<>();
    static final AtomicLong maxGap = new AtomicLong();
    static volatile boolean running = true;

    public static void main(String[] args) throws Exception {
        int objects = args.length > 0 ? Integer.parseInt(args[0]) : 2_000_000;
        boolean failed = false;

        live.add(new StringBuilder(MARKER).toString());
        for (int i = 0; i < objects; i++) live.add(new long[] {i, i * 31L});

        Thread mutator = new Thread(() -> {
            long last = System.nanoTime();
            while (running) {
                long now = System.nanoTime();
                maxGap.accumulateAndGet(now - last, Math::max);
                last = now;
                sink = new byte[64];
            }
        }, "mutator");
        mutator.setDaemon(true);
        mutator.start();
        Thread.sleep(200);

        Path dir = Files.createTempDirectory("fork-heap-dumper");
        String pid = Long.toString(ProcessHandle.current().pid());

        // 1. MXBean, live=true
        Path mx = dir.resolve("mx.hprof");
        maxGap.set(0);
        ManagementFactory.getPlatformMXBean(HotSpotDiagnosticMXBean.class).dumpHeap(mx.toString(), true);
        double mxStall = maxGap.get() / 1e6;
        failed |= !check("MXBEAN", mx, mxStall, objects, false);

        // 2. jcmd, gzip + parallel (the child must run it single-threaded)
        Path gz = dir.resolve("jcmd.hprof.gz");
        maxGap.set(0);
        int code = jcmd(pid, "-gz=1", "-parallel=4", gz.toString());
        failed |= code != 0 | !check("JCMD-GZ", gz, maxGap.get() / 1e6, objects, true);

        // 3. jcmd -all
        Path all = dir.resolve("jcmd-all.hprof");
        maxGap.set(0);
        code = jcmd(pid, "-all", all.toString());
        failed |= code != 0 | !check("JCMD-ALL", all, maxGap.get() / 1e6, objects, false);

        // 4. jmap
        Path jm = dir.resolve("jmap.hprof");
        maxGap.set(0);
        code = tool("jmap", "-dump:format=b,file=" + jm, pid);
        failed |= code != 0 | !check("JMAP", jm, maxGap.get() / 1e6, objects, false);

        // the parent keeps working after the children are gone
        for (int i = 0; i < 1000; i++) sink = new long[100];
        System.gc();

        running = false;
        String keep = System.getProperty("demo.keep"); // keep one dump for external checks
        if (keep != null && Files.exists(all)) Files.move(all, Path.of(keep));
        for (Path p : List.of(mx, gz, all, jm)) Files.deleteIfExists(p);
        Files.deleteIfExists(dir);
        System.out.println(failed ? "FORK-DUMP-FAIL" : "FORK-DUMP-PASS");
        System.exit(failed ? 2 : 0);
    }

    static int jcmd(String pid, String... args) throws Exception {
        List<String> all = new ArrayList<>(List.of(pid, "GC.heap_dump"));
        all.addAll(List.of(args));
        return tool("jcmd", all.toArray(String[]::new));
    }

    /** Runs a JDK tool, prints its last output line, returns the exit code. */
    static int tool(String name, String... args) throws Exception {
        List<String> cmd = new ArrayList<>(List.of(
                Path.of(System.getProperty("java.home"), "bin", name).toString()));
        cmd.addAll(List.of(args));
        Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
        String out = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8).trim();
        int code = p.waitFor();
        System.out.println(name + " " + String.join(" ", args) + " -> " + out.lines().reduce((a, b) -> b).orElse(""));
        return code;
    }

    /** Waits for the file to appear (it is renamed into place when complete), then checks it. */
    static boolean check(String label, Path p, double stallMs, int objects, boolean gzip) throws Exception {
        long deadline = System.nanoTime() + 120_000_000_000L;
        while (!Files.exists(p) && System.nanoTime() < deadline) Thread.sleep(50);
        boolean exists = Files.exists(p);
        long size = exists ? Files.size(p) : -1;
        byte[] head = new byte[18];
        byte[] tail = new byte[9];
        boolean marker = false;
        boolean noLeftovers = !Files.exists(Path.of(p + ".part")) && !Files.exists(Path.of(p + ".p0"));
        if (exists) {
            if (gzip) {
                Path plain = Path.of(p + ".plain");
                try (InputStream in = new GZIPInputStream(Files.newInputStream(p))) {
                    Files.copy(in, plain);
                }
                marker = readEnds(plain, head, tail) && contains(plain, MARKER);
                Files.delete(plain);
            } else {
                marker = readEnds(p, head, tail) && contains(p, MARKER);
            }
        }
        boolean header = new String(head, StandardCharsets.US_ASCII).equals("JAVA PROFILE 1.0.2");
        boolean end = tail[0] == 0x2C && tail[5] == 0 && tail[6] == 0 && tail[7] == 0 && tail[8] == 0;
        boolean bigEnough = size > (gzip ? 1_000_000L : (long) objects * 30);
        System.out.printf("%s stall_ms=%.1f bytes=%d header=%b end=%b marker=%b noLeftovers=%b%n",
                label, stallMs, size, header, end, marker, noLeftovers);
        return exists && header && end && marker && noLeftovers && bigEnough;
    }

    static boolean readEnds(Path p, byte[] head, byte[] tail) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(p.toFile(), "r")) {
            if (f.length() < head.length + tail.length) return false;
            f.readFully(head);
            f.seek(f.length() - tail.length);
            f.readFully(tail);
            return true;
        }
    }

    static boolean contains(Path p, String s) throws IOException {
        byte[] needle = s.getBytes(StandardCharsets.ISO_8859_1);
        byte[] buf = new byte[1 << 20];
        int have = 0;
        try (InputStream in = Files.newInputStream(p)) {
            int r;
            while ((r = in.read(buf, have, buf.length - have)) > 0) {
                int n = have + r;
                outer:
                for (int i = 0; i + needle.length <= n; i++) {
                    for (int j = 0; j < needle.length; j++) if (buf[i + j] != needle[j]) continue outer;
                    return true;
                }
                have = Math.min(needle.length - 1, n);
                System.arraycopy(buf, n - have, buf, 0, have);
            }
        }
        return false;
    }
}
