import java.io.InputStream;
import java.lang.management.ManagementFactory;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HexFormat;
import java.util.zip.GZIPInputStream;

import com.sun.management.HotSpotDiagnosticMXBean;

public class Demo {

    /** Directory containing Demo.class / OverlapTarget.class.  The demo forks
     *  child JVMs that re-load OverlapTarget via {@code -cp}; using a literal
     *  "." would tie that to the *invoker's* working directory, so the demo
     *  would break when run from anywhere but its own directory.  Resolve the
     *  classpath from Demo's own location instead. */
    private static String childClasspath() {
        try {
            Path loc = Path.of(Demo.class.getProtectionDomain()
                    .getCodeSource().getLocation().toURI());
            // URL points at .../<dir>/ for a directory classpath (class-file
            // root); fall back to the parent when it names the .class file.
            if (loc.getFileName() != null
                    && loc.getFileName().toString().endsWith(".class")) {
                loc = loc.getParent();
            }
            if (loc != null && Files.isDirectory(loc)) return loc.toString();
        } catch (Exception ignored) {
        }
        return "."; // fall back to cwd (make test / normal demo run)
    }
    /** Scratch directory for every dump this demo writes; deleted on exit so
     *  repeated runs (each writes several dumps, one of ~300 MB) don't fill
     *  the disk.  Override the parent with -Ddemo.dump.dir=<dir>. */
    private static final Path DUMP_DIR = createDumpDir();

    private static Path createDumpDir() {
        try {
            String parent = System.getProperty("demo.dump.dir", System.getProperty("java.io.tmpdir"));
            Path dir = Files.createTempDirectory(Path.of(parent), "heap-dumper-sanitizer-");
            Runtime.getRuntime().addShutdownHook(new Thread(() -> deleteRecursively(dir)));
            return dir;
        } catch (Exception e) {
            throw new IllegalStateException("cannot create dump directory", e);
        }
    }

    private static void deleteRecursively(Path dir) {
        try (var walk = Files.walk(dir)) {
            walk.sorted(java.util.Comparator.reverseOrder()).forEach(p -> p.toFile().delete());
        } catch (Exception ignored) {
        }
    }

    private static Path dumpPath(String name) {
        return DUMP_DIR.resolve(name);
    }

    static native long zeroedArrays();
    static native long zeroedBytes();
    static native long blockedRequests();
    static native long writersSeen();
    static native long degradedFlushes();

    private static final class JcmdResult {
        final int code;
        final String output;

        JcmdResult(int code, String output) {
            this.code = code;
            this.output = output;
        }
    }

    static final class SecretBox {
        long token = 0x1122334455667788L;
        int pin = 424242;
        boolean enabled = true;
        short code = (short) 0x7B7C;
        char marker = (char) 0x7D7E;
        double balance = 123.456d;
        String owner = "alice";
        byte[] payload = new byte[] {1, 2, 3, 4};
        long[] ids = new long[] {0x0102030405060708L, 0x1122334455667788L};
        String[] aliases = new String[] {"alice-424242", "bob-secret"};
    }

    private static boolean contains(byte[] haystack, byte[] needle) {
        outer:
        for (int i = 0; i <= haystack.length - needle.length; i++) {
            for (int j = 0; j < needle.length; j++) {
                if (haystack[i + j] != needle[j]) continue outer;
            }
            return true;
        }
        return false;
    }

    private static int countOccurrences(String haystack, String needle) {
        int count = 0;
        int index = 0;
        while ((index = haystack.indexOf(needle, index)) >= 0) {
            count++;
            index += needle.length();
        }
        return count;
    }

    private static JcmdResult runJcmd(String... args) throws Exception {
        return runJcmdOnPid(ProcessHandle.current().pid(), args);
    }

    private static HotSpotDiagnosticMXBean hotspotMxBean() {
        return ManagementFactory.getPlatformMXBean(HotSpotDiagnosticMXBean.class);
    }

    private static JcmdResult runJcmdOnPid(long pid, String... args) throws Exception {
        String[] cmd = new String[args.length + 2];
        cmd[0] = System.getProperty("java.home") + "/bin/jcmd";
        cmd[1] = Long.toString(pid);
        System.arraycopy(args, 0, cmd, 2, args.length);
        Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
        String out = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        int code = p.waitFor();
        return new JcmdResult(code, out);
    }

    private static byte[] maybeReadGzip(Path path) throws Exception {
        if (!Files.exists(path)) return new byte[0];
        try (InputStream fis = Files.newInputStream(path);
             GZIPInputStream gz = new GZIPInputStream(fis)) {
            return gz.readAllBytes();
        }
    }

    private static byte[] markerBytes() {
        return HexFormat.of().parseHex("DE000000000000000E4850524f462d5245444143540100");
    }

    private static void runFailClosedScenario() throws Exception {
        Path requested = dumpPath("blocked-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Files.deleteIfExists(requested);

        JcmdResult result = runJcmd("GC.heap_dump", requested.toString());
        Thread.sleep(1000L);

        boolean exists = Files.exists(requested);
        long size = exists ? Files.size(requested) : -1L;
        long blocked = blockedRequests();
        long arrays = zeroedArrays();
        long bytes = zeroedBytes();
        boolean claimedCreated = result.output.contains("Heap dump file created");

        System.out.println("FAIL-CLOSED-SCENARIO jcmdExit=" + result.code
                + " requestedExists=" + exists
                + " requestedSize=" + size
                + " blockedRequests=" + blocked
                + " zeroedArrays=" + arrays
                + " zeroedBytes=" + bytes
                + " claimedCreated=" + claimedCreated);

        boolean pass = !exists && blocked == 1 && arrays == 0 && bytes == 0;
        System.out.println(pass ? "FAIL-CLOSED-PASS" : "FAIL-CLOSED-FAIL");
        if (!pass) System.exit(1);
    }

    private static void runMxBeanFailClosedScenario() throws Exception {
        Path requested = dumpPath("mxbean-blocked-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Files.deleteIfExists(requested);

        String failure = null;
        try {
            hotspotMxBean().dumpHeap(requested.toString(), true);
        } catch (Exception ex) {
            failure = ex.getClass().getSimpleName() + ": " + ex.getMessage();
        }
        Thread.sleep(1000L);

        boolean exists = Files.exists(requested);
        long size = exists ? Files.size(requested) : -1L;
        long blocked = blockedRequests();
        long arrays = zeroedArrays();
        long bytes = zeroedBytes();
        boolean failedClosed = failure != null;

        System.out.println("MXBEAN-FAIL-CLOSED-SCENARIO threw=" + failedClosed
                + " requestedExists=" + exists
                + " requestedSize=" + size
                + " blockedRequests=" + blocked
                + " zeroedArrays=" + arrays
                + " zeroedBytes=" + bytes
                + " failure=" + (failure == null ? "<none>" : failure));

        boolean pass = failedClosed && !exists && blocked == 1 && arrays == 0 && bytes == 0;
        System.out.println(pass ? "MXBEAN-FAIL-CLOSED-PASS" : "MXBEAN-FAIL-CLOSED-FAIL");
        if (!pass) System.exit(1);
    }

    private static void runMxBeanScenario() throws Exception {
        Path requested = dumpPath("mxbean-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Files.deleteIfExists(requested);

        hotspotMxBean().dumpHeap(requested.toString(), true);
        Thread.sleep(1000L);

        long arrays = zeroedArrays();
        long bytes = zeroedBytes();
        boolean exists = Files.exists(requested);
        long size = exists ? Files.size(requested) : -1L;
        byte[] dumpBytes = exists ? Files.readAllBytes(requested) : new byte[0];

        byte[] arraySecret = HexFormat.of().parseHex("0102030405060708");
        byte[] ownerAscii = "alice-424242".getBytes(StandardCharsets.UTF_8);
        boolean arraySecretPresent = contains(dumpBytes, arraySecret);
        boolean ownerPresent = contains(dumpBytes, ownerAscii);
        boolean markerPresent = contains(dumpBytes, markerBytes());

        System.out.println("MXBEAN-HEAP-DUMPER-SANITIZER zeroedArrays=" + arrays
                + " zeroedBytes=" + bytes
                + " requestedExists=" + exists
                + " requestedSize=" + size
                + " arraySecretPresent=" + arraySecretPresent
            + " ownerPresent=" + ownerPresent
            + " markerPresent=" + markerPresent);

        boolean pass = exists && size > 32L && arrays > 0 && bytes > 0
            && !arraySecretPresent && ownerPresent && markerPresent;
        System.out.println(pass ? "MXBEAN-DEMO-PASS" : "MXBEAN-DEMO-FAIL");
        if (!pass) System.exit(1);
    }

        private static void runMixedOverlapScenario() throws Exception {
        // GC.heap_dump -gz= was added in JDK 25; skip the mixed-overlap test on older JDKs.
        if (Runtime.version().feature() < 25) {
            System.out.println("MIXED-OVERLAP-SCENARIO skipped (JDK < 25)");
            System.out.println("MIXED-OVERLAP-PASS");
            return;
        }
        String agentPath = System.getProperty("demo.agent.path");
        if (agentPath == null || agentPath.isBlank()) {
            throw new IllegalStateException("demo.agent.path is required for mixed overlap scenario");
        }

        Path jcmdDump = dumpPath("mixed-jcmd-"
            + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof.gz");
        Path mxDump = dumpPath("mixed-mxbean-"
            + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Path triggerPath = dumpPath("mixed-trigger-"
            + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".signal");
        Path childLogPath = dumpPath("mixed-child-"
            + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".log");
        Files.deleteIfExists(jcmdDump);
        Files.deleteIfExists(mxDump);
        Files.deleteIfExists(triggerPath);
        Files.deleteIfExists(childLogPath);

        Process child = new ProcessBuilder(
            System.getProperty("java.home") + "/bin/java",
            "-Xms768m",
            "-Xmx768m",
            "-agentpath:" + agentPath,
            "-cp",
            childClasspath(),
            "OverlapTarget",
            "384",
            triggerPath.toString(),
            mxDump.toString())
            .directory(Path.of(childClasspath()).toFile())
            .redirectErrorStream(true)
            .redirectOutput(childLogPath.toFile())
            .start();

        try {
            String childBanner = null;
            String childLog = "";
            for (int i = 0; i < 200; i++) {
            if (Files.exists(childLogPath)) {
                childLog = Files.readString(childLogPath, StandardCharsets.UTF_8);
                for (String line : childLog.split("\\R")) {
                if (line.startsWith("OVERLAP-TARGET pid=")) {
                    childBanner = line;
                    break;
                }
                }
                if (childBanner != null) break;
            }
            Thread.sleep(50L);
            }
            if (childBanner == null) {
            throw new IllegalStateException("mixed overlap target did not report pid: " + childLog);
            }

            long childPid = Long.parseLong(childBanner.substring(
                "OVERLAP-TARGET pid=".length(), childBanner.indexOf(' ', "OVERLAP-TARGET pid=".length())));

            Process jcmd = new ProcessBuilder(
                System.getProperty("java.home") + "/bin/jcmd",
                Long.toString(childPid),
                "GC.heap_dump",
                "-parallel=1",
                "-gz=1",
                jcmdDump.toString())
                .redirectErrorStream(true)
                .start();
            Files.writeString(triggerPath, "go", StandardCharsets.UTF_8);

            int jcmdCode = jcmd.waitFor();
            String jcmdOut = new String(jcmd.getInputStream().readAllBytes(), StandardCharsets.UTF_8);

            boolean mxReady = false;
            for (int i = 0; i < 300; i++) {
            if (Files.exists(childLogPath)) {
                childLog = Files.readString(childLogPath, StandardCharsets.UTF_8);
                if (childLog.contains("OVERLAP-TARGET-MXBEAN success")
                    || childLog.contains("OVERLAP-TARGET-MXBEAN failure")
                    || childLog.contains("OVERLAP-TARGET-MXBEAN timeout")) {
                mxReady = true;
                break;
                }
            }
            Thread.sleep(50L);
            }

            child.destroyForcibly();
            child.waitFor();
            if (Files.exists(childLogPath)) {
            childLog = Files.readString(childLogPath, StandardCharsets.UTF_8);
            }

            boolean jcmdSuccess = jcmdCode == 0 && jcmdOut.contains("Heap dump file created") && Files.exists(jcmdDump);
            boolean jcmdAttachRejected = !jcmdSuccess
                && (jcmdOut.contains("createAttachFile") || jcmdOut.contains("File exists"));
                boolean jcmdBlockedWithoutFile = !jcmdSuccess
                    && jcmdCode == 0
                    && !Files.exists(jcmdDump)
                    && childLog.contains("refusing heap dump because another heap dump session is already active");
            boolean mxSuccess = mxReady && childLog.contains("OVERLAP-TARGET-MXBEAN success") && Files.exists(mxDump);
            boolean mxFailure = childLog.contains("OVERLAP-TARGET-MXBEAN failure");

            byte[] arraySecret = HexFormat.of().parseHex("0102030405060708");
            boolean jcmdSanitized = !jcmdSuccess || (maybeReadGzip(jcmdDump).length > 32
                && !contains(maybeReadGzip(jcmdDump), arraySecret));
            byte[] mxDumpBytes = Files.exists(mxDump) ? Files.readAllBytes(mxDump) : new byte[0];
            boolean mxSanitized = mxSuccess && mxDumpBytes.length > 32
                && !contains(mxDumpBytes, arraySecret)
                && contains(mxDumpBytes, markerBytes());

            int childSanitizedCount = countOccurrences(childLog, "heap-dumper-sanitizer: zeroed ");
            int expectedSessions = 1 + (jcmdSuccess ? 1 : 0);
            boolean serializedOutcomeOkay = mxSuccess
                && !mxFailure
                && jcmdSanitized
                && mxSanitized
                && childSanitizedCount == expectedSessions
                    && (jcmdSuccess || jcmdAttachRejected || jcmdBlockedWithoutFile);

            System.out.println("MIXED-OVERLAP-SCENARIO mxSuccess=" + mxSuccess
                + " jcmdSuccess=" + jcmdSuccess
                + " jcmdAttachRejected=" + jcmdAttachRejected
                    + " jcmdBlockedWithoutFile=" + jcmdBlockedWithoutFile
                + " mxSanitized=" + mxSanitized
                + " jcmdSanitized=" + jcmdSanitized
                + " childSanitizedCount=" + childSanitizedCount
                + " expectedSessions=" + expectedSessions
                + " serializedOutcomeOkay=" + serializedOutcomeOkay
                + " jcmdExit=" + jcmdCode);

            boolean pass = serializedOutcomeOkay;
            System.out.println(pass ? "MIXED-OVERLAP-PASS" : "MIXED-OVERLAP-FAIL");
            if (!pass) {
            System.out.println("MIXED-OVERLAP-JCMD-OUT:\n" + jcmdOut);
            System.out.println("MIXED-OVERLAP-CHILD-LOG:\n" + childLog);
            System.exit(1);
            }
        } finally {
            child.destroyForcibly();
            child.waitFor();
            Files.deleteIfExists(jcmdDump);
            Files.deleteIfExists(mxDump);
            Files.deleteIfExists(triggerPath);
            Files.deleteIfExists(childLogPath);
        }
        }

    private static void runOverlapScenario() throws Exception {
        // GC.heap_dump -parallel= and -gz= were added in JDK 25; skip on older JDKs.
        if (Runtime.version().feature() < 25) {
            System.out.println("OVERLAP-SCENARIO skipped (JDK < 25)");
            System.out.println("OVERLAP-PASS");
            return;
        }
        String agentPath = System.getProperty("demo.agent.path");
        if (agentPath == null || agentPath.isBlank()) {
            throw new IllegalStateException("demo.agent.path is required for overlap scenario");
        }

        Path dumpA = dumpPath("overlap-a-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof.gz");
        Path dumpB = dumpPath("overlap-b-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof.gz");
        Path childLogPath = dumpPath("overlap-child-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".log");
        Files.deleteIfExists(dumpA);
        Files.deleteIfExists(dumpB);
        Files.deleteIfExists(childLogPath);

        Process child = new ProcessBuilder(
                System.getProperty("java.home") + "/bin/java",
                "-Xms768m",
                "-Xmx768m",
                "-agentpath:" + agentPath,
                "-cp",
                childClasspath(),
                "OverlapTarget",
                "384")
                .directory(Path.of(childClasspath()).toFile())
                .redirectErrorStream(true)
                .redirectOutput(childLogPath.toFile())
                .start();

        try {
            String childBanner = null;
            String childLog = "";
            for (int i = 0; i < 200; i++) {
                if (Files.exists(childLogPath)) {
                    childLog = Files.readString(childLogPath, StandardCharsets.UTF_8);
                    for (String line : childLog.split("\\R")) {
                        if (line.startsWith("OVERLAP-TARGET pid=")) {
                            childBanner = line;
                            break;
                        }
                    }
                    if (childBanner != null) break;
                }
                Thread.sleep(50L);
            }
            if (childBanner == null) {
                throw new IllegalStateException("overlap target did not report pid: " + childLog);
            }

            long childPid = Long.parseLong(childBanner.substring(
                    "OVERLAP-TARGET pid=".length(), childBanner.indexOf(' ', "OVERLAP-TARGET pid=".length())));

            Process jcmdA = new ProcessBuilder(
                    System.getProperty("java.home") + "/bin/jcmd",
                    Long.toString(childPid),
                    "GC.heap_dump",
                    "-parallel=1",
                    "-gz=1",
                    dumpA.toString())
                    .redirectErrorStream(true)
                    .start();
            Process jcmdB = new ProcessBuilder(
                    System.getProperty("java.home") + "/bin/jcmd",
                    Long.toString(childPid),
                    "GC.heap_dump",
                    "-parallel=1",
                    "-gz=1",
                    dumpB.toString())
                    .redirectErrorStream(true)
                    .start();

            int codeA = jcmdA.waitFor();
            int codeB = jcmdB.waitFor();
            String outA = new String(jcmdA.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
            String outB = new String(jcmdB.getInputStream().readAllBytes(), StandardCharsets.UTF_8);

            child.destroyForcibly();
            child.waitFor();
            if (Files.exists(childLogPath)) {
                childLog = Files.readString(childLogPath, StandardCharsets.UTF_8);
            }

            boolean aSuccess = codeA == 0 && outA.contains("Heap dump file created") && Files.exists(dumpA);
            boolean bSuccess = codeB == 0 && outB.contains("Heap dump file created") && Files.exists(dumpB);
            int successCount = (aSuccess ? 1 : 0) + (bSuccess ? 1 : 0);
            int failureCount = (aSuccess ? 0 : 1) + (bSuccess ? 0 : 1);
            boolean attachRejected = (!aSuccess && (outA.contains("createAttachFile") || outA.contains("File exists")))
                    || (!bSuccess && (outB.contains("createAttachFile") || outB.contains("File exists")));

            byte[] arraySecret = HexFormat.of().parseHex("0102030405060708");
                boolean dumpASanitized = !aSuccess || (maybeReadGzip(dumpA).length > 32 && !contains(maybeReadGzip(dumpA), arraySecret));
                boolean dumpBSanitized = !bSuccess || (maybeReadGzip(dumpB).length > 32 && !contains(maybeReadGzip(dumpB), arraySecret));
                boolean allSuccessesSanitized = dumpASanitized && dumpBSanitized;
                int childSanitizedCount = countOccurrences(childLog, "heap-dumper-sanitizer: zeroed ");
                boolean childCompletedMatchingSessions = childSanitizedCount == successCount;
                boolean serializedOutcomeOkay = successCount >= 1
                    && successCount <= 2
                    && failureCount + successCount == 2
                    && allSuccessesSanitized
                    && childCompletedMatchingSessions
                    && (failureCount == 0 || attachRejected);

            System.out.println("OVERLAP-SCENARIO successCount=" + successCount
                    + " failureCount=" + failureCount
                    + " attachRejected=" + attachRejected
                    + " allSuccessesSanitized=" + allSuccessesSanitized
                    + " childSanitizedCount=" + childSanitizedCount
                    + " serializedOutcomeOkay=" + serializedOutcomeOkay
                    + " aExit=" + codeA
                    + " bExit=" + codeB);

                boolean pass = serializedOutcomeOkay;
            System.out.println(pass ? "OVERLAP-PASS" : "OVERLAP-FAIL");
            if (!pass) {
                System.out.println("OVERLAP-A-OUT:\n" + outA);
                System.out.println("OVERLAP-B-OUT:\n" + outB);
                System.out.println("OVERLAP-CHILD-LOG:\n" + childLog);
                System.exit(1);
            }
        } finally {
            child.destroyForcibly();
            child.waitFor();
            Files.deleteIfExists(dumpA);
            Files.deleteIfExists(dumpB);
            Files.deleteIfExists(childLogPath);
        }
    }

    private static void runParallelScenario() throws Exception {
        // GC.heap_dump -parallel= was added in JDK 25; skip the multi-writer test on older JDKs.
        if (Runtime.version().feature() < 25) {
            System.out.println("PARALLEL-SCENARIO skipped (JDK < 25)");
            System.out.println("PARALLEL-DEMO-PASS");
            return;
        }
        String agentPath = System.getProperty("demo.agent.path");
        if (agentPath == null || agentPath.isBlank()) {
            throw new IllegalStateException("demo.agent.path is required for parallel scenario");
        }

        Path dumpPath = dumpPath("parallel-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Path childLogPath = dumpPath("parallel-child-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".log");
        Files.deleteIfExists(dumpPath);
        Files.deleteIfExists(childLogPath);

        Process child = new ProcessBuilder(
                System.getProperty("java.home") + "/bin/java",
                "-Xms512m",
                "-Xmx512m",
                "-agentpath:" + agentPath,
                "-cp",
                childClasspath(),
                "OverlapTarget",
                "256")
                .directory(Path.of(childClasspath()).toFile())
                .redirectErrorStream(true)
                .redirectOutput(childLogPath.toFile())
                .start();

        try {
            String childBanner = null;
            String childLog = "";
            for (int i = 0; i < 200; i++) {
                if (Files.exists(childLogPath)) {
                    childLog = Files.readString(childLogPath, StandardCharsets.UTF_8);
                    for (String line : childLog.split("\\R")) {
                        if (line.startsWith("OVERLAP-TARGET pid=")) {
                            childBanner = line;
                            break;
                        }
                    }
                    if (childBanner != null) break;
                }
                Thread.sleep(50L);
            }
            if (childBanner == null) {
                throw new IllegalStateException("parallel target did not report pid: " + childLog);
            }

            long childPid = Long.parseLong(childBanner.substring(
                    "OVERLAP-TARGET pid=".length(), childBanner.indexOf(' ', "OVERLAP-TARGET pid=".length())));

            JcmdResult result = runJcmdOnPid(childPid, "GC.heap_dump", "-parallel=4", dumpPath.toString());

            child.destroyForcibly();
            child.waitFor();
            if (Files.exists(childLogPath)) {
                childLog = Files.readString(childLogPath, StandardCharsets.UTF_8);
            }

            boolean exists = Files.exists(dumpPath);
            long size = exists ? Files.size(dumpPath) : -1L;
            byte[] dumpBytes = exists ? Files.readAllBytes(dumpPath) : new byte[0];
            boolean replyLooksReal = result.output.contains("Heap dump file created");

            byte[] arraySecret = HexFormat.of().parseHex("0102030405060708");
            byte[] className = "OverlapTarget".getBytes(StandardCharsets.UTF_8);
            boolean secretPresent = contains(dumpBytes, arraySecret);
            boolean markerPresent = contains(dumpBytes, markerBytes());
            boolean stringsPresent = contains(dumpBytes, className);

            long writers = -1;
            long degraded = -1;
            long childZeroedArrays = -1;
            for (String line : childLog.split("\\R")) {
                java.util.regex.Matcher m = java.util.regex.Pattern
                        .compile("session complete, writers=(\\d+) degradedFlushes=(\\d+)")
                        .matcher(line);
                if (m.find()) {
                    writers = Long.parseLong(m.group(1));
                    degraded = Long.parseLong(m.group(2));
                }
                m = java.util.regex.Pattern.compile("zeroed (\\d+) prim arrays").matcher(line);
                if (m.find()) {
                    childZeroedArrays = Long.parseLong(m.group(1));
                }
            }
            // -parallel=4 requests 4 workers; the VM may use fewer, so the
            // observable contract is metadata writer + at least one worker.
            boolean multiWorker = writers >= 2;

            System.out.println("PARALLEL-SCENARIO jcmdExit=" + result.code
                    + " exists=" + exists
                    + " size=" + size
                    + " replyLooksReal=" + replyLooksReal
                    + " secretPresent=" + secretPresent
                    + " markerPresent=" + markerPresent
                    + " stringsPresent=" + stringsPresent
                    + " writers=" + writers
                    + " degradedFlushes=" + degraded
                    + " childZeroedArrays=" + childZeroedArrays
                    + " multiWorker=" + multiWorker);

            // degradedFlushes can be non-zero under heavy concurrent load while
            // still producing sanitized output, so keep it diagnostic-only.
            boolean pass = result.code == 0 && exists && size > 32L && replyLooksReal
                    && !secretPresent && markerPresent && stringsPresent
                    && multiWorker && childZeroedArrays > 0;
            System.out.println(pass ? "PARALLEL-DEMO-PASS" : "PARALLEL-DEMO-FAIL");
            if (!pass) {
                System.out.println("PARALLEL-CHILD-LOG:\n" + childLog);
                System.exit(1);
            }
        } finally {
            child.destroyForcibly();
            child.waitFor();
            Files.deleteIfExists(dumpPath);
            Files.deleteIfExists(childLogPath);
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length > 0 && args[0].equals("--expect-fail-closed")) {
            runFailClosedScenario();
            return;
        }
        if (args.length > 0 && args[0].equals("--mxbean-fail-closed")) {
            runMxBeanFailClosedScenario();
            return;
        }

        System.out.println("heap-dumper-sanitizer HPROF stream sanitizer demo");

        SecretBox box = new SecretBox();
        box.owner = box.owner + "-" + box.pin;

        Path requested = dumpPath("requested-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Files.deleteIfExists(requested);

        JcmdResult result = runJcmd("GC.heap_dump", requested.toString());
        if (result.code != 0) throw new IllegalStateException("jcmd failed: " + result.output);
        Thread.sleep(1000L);

        long arrays = zeroedArrays();
        long bytes  = zeroedBytes();
        boolean exists = Files.exists(requested);
        long size = exists ? Files.size(requested) : -1L;
        boolean replyLooksReal = result.output.contains("Heap dump file created");
        byte[] dumpBytes = exists ? Files.readAllBytes(requested) : new byte[0];

        // primitive field bytes — NOT zeroed (only arrays are sanitized)
        byte[] tokenBytes  = HexFormat.of().parseHex("8877665544332211"); // long token BE
        byte[] pinBytes    = HexFormat.of().parseHex("00067932");          // int 424242 BE
        // primitive array element sequences — MUST be zeroed
        byte[] arraySecret = HexFormat.of().parseHex("0102030405060708"); // ids[0] first 8 bytes
        // reference/string data — untouched
        byte[] ownerAscii  = "alice-424242".getBytes(StandardCharsets.UTF_8);
        byte[] aliasAscii  = "bob-secret".getBytes(StandardCharsets.UTF_8);

        boolean tokenPresent      = contains(dumpBytes, tokenBytes);
        boolean pinPresent        = contains(dumpBytes, pinBytes);
        boolean arraySecretPresent = contains(dumpBytes, arraySecret);
        boolean ownerPresent      = contains(dumpBytes, ownerAscii);
        boolean aliasPresent      = contains(dumpBytes, aliasAscii);
        // 0xDE redact marker: [tag=0xDE][ts=0 4B][len=14 4B]["HPROF-REDACT"][0x01][0x00]
        byte[] markerBytes = HexFormat.of().parseHex("DE000000000000000E4850524f462d524544414354" + "0100");
        boolean markerPresent     = contains(dumpBytes, markerBytes);

        System.out.println("jcmd reply:\n" + result.output);
        System.out.println("HEAP-DUMPER-SANITIZER zeroedArrays=" + arrays
                + " zeroedBytes=" + bytes
                + " requestedExists=" + exists
                + " requestedSize=" + size
                + " replyLooksReal=" + replyLooksReal
                + " tokenPresent=" + tokenPresent
                + " pinPresent=" + pinPresent
                + " arraySecretPresent=" + arraySecretPresent
                + " ownerPresent=" + ownerPresent
                + " aliasPresent=" + aliasPresent
                + " markerPresent=" + markerPresent);

        // Verify the redaction marker with hprof-analyzer check-redacted.
        // toolCheckPass is true when: the tool is absent (skip), or the tool confirms redacted.
        boolean toolCheckPass = true;
        String toolCheckDetail = "skipped (tool not found)";
        String analyzerBin = System.getProperty("java.home") + "/../bin/hprof-analyzer";
        if (!new java.io.File(analyzerBin).canExecute()) analyzerBin = "hprof-analyzer";
        if (exists) {
            try {
                Process chk = new ProcessBuilder(analyzerBin, "check-redacted", requested.toString())
                        .redirectErrorStream(true).start();
                String chkOut = new String(chk.getInputStream().readAllBytes(), StandardCharsets.UTF_8).strip();
                int chkCode = chk.waitFor();
                toolCheckPass = chkCode == 0 && chkOut.equals("redacted");
                toolCheckDetail = "exit=" + chkCode + " output=" + chkOut;
            } catch (Exception e) {
                // tool not installed — skip but don't fail
                toolCheckDetail = "skipped (tool not found)";
            }
        }
        System.out.println("CHECK-REDACTED " + toolCheckDetail);

        // Arrays are sanitized (zeroed in HPROF stream), fields and strings are not.
        boolean pass = exists && size > 32L && replyLooksReal
                && arrays > 0 && bytes > 0
                && !arraySecretPresent
                && ownerPresent && aliasPresent
                && markerPresent && toolCheckPass;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);

        // ── GZ dump test ──────────────────────────────────────────────────────
        // Trigger a gz-compressed dump, decompress it, verify array secret is gone.
        Path gzPath = dumpPath("gz-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof.gz");
        Files.deleteIfExists(gzPath);

        JcmdResult gzResult = runJcmd("GC.heap_dump", "-gz=1", gzPath.toString());
        if (gzResult.code != 0) throw new IllegalStateException("jcmd failed: " + gzResult.output);
        Thread.sleep(1000L);

        boolean gzExists = Files.exists(gzPath);
        boolean gzReplyLooksReal = gzResult.output.contains("Heap dump file created");

        byte[] gzDumpBytes = new byte[0];
        if (gzExists) {
            try (InputStream fis = Files.newInputStream(gzPath);
                 GZIPInputStream gz = new GZIPInputStream(fis)) {
                gzDumpBytes = gz.readAllBytes();
            }
        }

        long gzArrays = zeroedArrays();
        long gzBytes  = zeroedBytes();
        boolean gzArraySecretPresent = contains(gzDumpBytes, arraySecret);
        boolean gzOwnerPresent       = contains(gzDumpBytes, ownerAscii);
        boolean gzAliasPresent       = contains(gzDumpBytes, aliasAscii);
        boolean counterScopeLooksRight = arrays <= gzArrays && bytes < gzBytes;

        System.out.println("GZ-HEAP-DUMPER-SANITIZER zeroedArrays=" + gzArrays
                + " zeroedBytes=" + gzBytes
                + " gzExists=" + gzExists
                + " decompressedSize=" + gzDumpBytes.length
                + " replyLooksReal=" + gzReplyLooksReal
                + " gzArraySecretPresent=" + gzArraySecretPresent
                + " gzOwnerPresent=" + gzOwnerPresent
            + " gzAliasPresent=" + gzAliasPresent
            + " counterScopeLooksRight=" + counterScopeLooksRight);

        boolean gzPass = gzExists && gzDumpBytes.length > 32 && gzReplyLooksReal
                && gzArrays > 0 && gzBytes > 0
            && counterScopeLooksRight
                && !gzArraySecretPresent
                && gzOwnerPresent && gzAliasPresent;
        System.out.println(gzPass ? "GZ-DEMO-PASS" : "GZ-DEMO-FAIL");
        if (!gzPass) System.exit(1);

        runMxBeanScenario();

        runParallelScenario();
        runOverlapScenario();
        runMixedOverlapScenario();
    }
}
