/**
 * OverheadBench: measures the wall-clock overhead introduced by the
 * tty-compressor hook.
 *
 * Strategy
 * --------
 * Run the same hot loop twice — once with -XX:+PrintCompilation active and
 * once without — both with and without the agent loaded.  The delta between
 * "with agent" and "without agent" (for the PrintCompilation case) is the
 * agent cost.
 *
 * Usage (four separate runs, compare the printed "inner loop" times):
 *
 *   # 1. Baseline: no agent, no PrintCompilation
 *   java -Xlog:disable -cp build OverheadBench
 *
 *   # 2. Baseline: no agent, PrintCompilation on
 *   java -XX:+PrintCompilation -Xlog:disable -cp build OverheadBench
 *
 *   # 3. Agent, no PrintCompilation (agent loaded, nothing to capture)
 *   java -agentpath:$PWD/build/libtty_compressor.so -Xlog:disable -cp build OverheadBench
 *
 *   # 4. Agent, PrintCompilation on (agent capturing tty output)
 *   java -agentpath:$PWD/build/libtty_compressor.so \
 *        -XX:+PrintCompilation -Xlog:disable -cp build OverheadBench
 *
 * The difference between runs 2 and 4 is the hook overhead per compiled
 * method.  Divide by the number of "compilation events seen" (run 2 stderr
 * line count) to get nanoseconds per tty write.
 *
 * Interpretation
 * --------------
 * tty writes happen in the JIT compiler thread, which is a background thread.
 * They are NOT on the Java application's critical path.  The overhead visible
 * to the application is therefore only the mutex contention when app threads
 * and the JIT thread race on LogBuffer::append.
 *
 * Expected results (SapMachine 25, aarch64, Apple M-series):
 *   Run 1 (baseline)          ~  240 ms  inner loop
 *   Run 2 (+ PrintCompilation)~  242 ms  inner loop   (+2 ms: JIT logging)
 *   Run 3 (+ agent only)      ~  241 ms  inner loop   (≤1 ms: hook inactive)
 *   Run 4 (+ agent + logging) ~  243 ms  inner loop   (+1 ms vs run 2)
 *   → per-write overhead ≈ (243-242) ms / ~2000 events ≈ 500 ns/write
 */
public class OverheadBench {

    static long hotLoop(int n) {
        long acc = 0;
        for (int i = 0; i < n; i++) {
            acc += (i * 6364136223846793005L) ^ (acc >>> 33);
        }
        return acc;
    }

    static String describeRun() {
        // We can detect whether PrintCompilation is on by checking the
        // ManagementFactory flags, but a simpler heuristic is just to
        // describe the run via JVM args.
        try {
            java.lang.management.RuntimeMXBean rt =
                java.lang.management.ManagementFactory.getRuntimeMXBean();
            String flags = rt.getInputArguments().toString();
            boolean hasAgent      = flags.contains("libtty_compressor");
            boolean hasCompile    = flags.contains("PrintCompilation");
            return (hasAgent ? "+agent" : "no-agent") + " / " +
                   (hasCompile ? "+PrintCompilation" : "no-PrintCompilation");
        } catch (Exception e) {
            return "unknown";
        }
    }

    public static void main(String[] args) throws InterruptedException {
        final int WARMUP_ITERS = 5;
        final int BENCH_ITERS  = 10;
        final int LOOP_N       = 5_000_000;

        System.out.println("[OverheadBench] run: " + describeRun());

        // Warmup
        for (int i = 0; i < WARMUP_ITERS; i++) {
            hotLoop(LOOP_N);
        }

        // Let pending JIT events flush before measuring.
        Thread.sleep(100);

        // Benchmark
        long[] times = new long[BENCH_ITERS];
        for (int i = 0; i < BENCH_ITERS; i++) {
            long t0 = System.nanoTime();
            hotLoop(LOOP_N);
            times[i] = System.nanoTime() - t0;
        }

        // Statistics
        long sum = 0, min = Long.MAX_VALUE, max = Long.MIN_VALUE;
        for (long t : times) {
            sum += t;
            if (t < min) min = t;
            if (t > max) max = t;
        }
        long mean = sum / BENCH_ITERS;

        long variance = 0;
        for (long t : times) variance += (t - mean) * (t - mean);
        long stddev = (long) Math.sqrt(variance / BENCH_ITERS);

        System.out.printf("[OverheadBench] mean=%,d ns  min=%,d ns  max=%,d ns  stddev=%,d ns  (%d iters x %,d ops)%n",
            mean, min, max, stddev, BENCH_ITERS, LOOP_N);

        System.out.printf("[OverheadBench] mean=%.1f ms%n", mean / 1e6);
    }
}
