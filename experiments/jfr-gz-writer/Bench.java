import jdk.jfr.Recording;
import java.io.*;
import java.lang.reflect.InvocationTargetException;
import java.nio.file.*;
import java.util.*;

/**
 * Runs a JFR recording around a Renaissance benchmark invocation and reports sizes.
 *
 * Usage:
 *   plain <jar> <benchmark|all> <reps> <jfr_path>
 *   agent <jar> <benchmark|all> <reps> <jfr_path> <out_path>
 *
 * "all" passes "all" directly to Renaissance's Launcher, which runs every benchmark
 * at its own default repetition count in a single JVM invocation.
 * <reps> is ignored when benchmark=all.
 *
 * Output line:
 *   BENCH mode=<mode> benchmark=<name> jfr_bytes=<N> out_bytes=<N> ms=<N>
 *
 * NOTE: When benchmark=all, Renaissance calls System.exit(1) if any benchmarks fail
 * (e.g. Spark benchmarks on JDK 25). The BENCH line is printed via a shutdown hook
 * so it is always emitted regardless of exit code.
 */
public class Bench {

    public static void main(String[] args) throws Exception {
        if (args.length < 5) {
            System.err.println("usage: Bench plain|agent <jar> <benchmark|all> <reps> <jfr_path> [out_path]");
            System.exit(1);
        }
        String mode      = args[0];
        String benchmark = args[2];
        int    reps      = Integer.parseInt(args[3]);
        Path   jfrPath   = Path.of(args[4]);
        Path   outPath   = args.length > 5 ? Path.of(args[5]) : null;

        boolean agent = "agent".equals(mode);
        boolean all   = "all".equals(benchmark);

        Files.deleteIfExists(jfrPath);
        if (outPath != null) Files.deleteIfExists(outPath);

        Recording rec = new Recording();
        if (!agent) rec.setDestination(jfrPath);
        rec.start();

        long t0 = System.currentTimeMillis();

        // Install shutdown hook BEFORE invoking launcher so it fires even on System.exit().
        // Captures timing and file sizes at JVM shutdown time.
        final long startTime  = t0;
        final Path jfrPathFin = jfrPath;
        final Path outPathFin = outPath;
        final String modeFin  = mode;
        final String benchFin = benchmark;
        final boolean agentFin = agent;
        Thread shutdownHook = new Thread(() -> {
            try {
                // In agent mode, wait for the compressor thread to finish (up to 30s).
                // rec.stop()/close() may not have been called yet if System.exit() fired
                // during Launcher.main() — the agent's VMDeath callback joins the thread,
                // so by the time shutdown hooks run the file should already be stable.
                // awaitFile provides a safety net in case timing is tight.
                if (agentFin && outPathFin != null)
                    awaitFile(outPathFin, 30_000);

                long elapsed = System.currentTimeMillis() - startTime;
                long jfrSize = Files.exists(jfrPathFin) ? Files.size(jfrPathFin) : 0L;
                long outSize = (outPathFin != null && Files.exists(outPathFin)) ? Files.size(outPathFin) : 0L;
                System.out.println("BENCH"
                        + " mode="      + modeFin
                        + " benchmark=" + benchFin
                        + " jfr_bytes=" + jfrSize
                        + " out_bytes=" + outSize
                        + " ms="        + elapsed);
            } catch (Exception e) {
                System.err.println("Bench shutdown hook error: " + e);
            }
        }, "bench-shutdown-hook");
        Runtime.getRuntime().addShutdownHook(shutdownHook);

        String jar = args[1];
        String[] launcherArgs = all
                ? new String[]{ "all" }
                : new String[]{ "--repetitions", String.valueOf(reps), benchmark };

        ClassLoader cl = new java.net.URLClassLoader(
                new java.net.URL[]{ Path.of(jar).toUri().toURL() },
                ClassLoader.getSystemClassLoader());
        Class<?> launcher = cl.loadClass("org.renaissance.core.Launcher");
        launcher.getMethod("main", String[].class).invoke(null, (Object) launcherArgs);

        long elapsed = System.currentTimeMillis() - t0;

        rec.stop();
        rec.close();

        // Wait for the agent's compressor thread to finish writing.
        if (agent && outPath != null)
            awaitFile(outPath, 30_000);

        // Deregister the shutdown hook — we'll print the BENCH line ourselves below.
        // (If System.exit() was called during launcher.invoke(), we never reach here
        //  and the shutdown hook fires instead.)
        Runtime.getRuntime().removeShutdownHook(shutdownHook);

        long jfrSize = Files.exists(jfrPath) ? Files.size(jfrPath) : 0L;
        long outSize = (outPath != null && Files.exists(outPath)) ? Files.size(outPath) : 0L;

        System.out.println("BENCH"
                + " mode="      + mode
                + " benchmark=" + benchmark
                + " jfr_bytes=" + jfrSize
                + " out_bytes=" + outSize
                + " ms="        + elapsed);
    }

    /** Poll until the output file exists and is stable (size unchanged for 200 ms). */
    private static void awaitFile(Path p, long timeoutMs) throws InterruptedException {
        long deadline = System.currentTimeMillis() + timeoutMs;
        long lastSize = -1;
        int  stable   = 0;
        while (System.currentTimeMillis() < deadline) {
            Thread.sleep(100);
            if (!Files.exists(p)) { stable = 0; continue; }
            long sz;
            try { sz = Files.size(p); } catch (Exception e) { continue; }
            if (sz > 0 && sz == lastSize) {
                if (++stable >= 2) return;
            } else {
                stable   = 0;
                lastSize = sz;
            }
        }
    }
}
