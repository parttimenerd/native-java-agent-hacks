/**
 * StressTtyTest: exercises the tty stream more heavily than Test.java.
 *
 * Drives PrintCompilation through two phases:
 *   1. Warm-up loop — compiles a variety of hot methods at tiers 1-4.
 *   2. Deoptimisation + recompilation cycle — triggers "made not entrant"
 *      and "made zombie" lines in the tty log.
 *
 * Captures are expected to be 10-50× larger than a plain Test.java run.
 *
 * Run:
 *   java -agentpath:$PWD/libtty_compressor.dylib=verbose \
 *        -XX:+PrintCompilation \
 *        -XX:+PrintDeoptimizationDetails \
 *        -Xlog:disable \
 *        -cp . StressTtyTest
 */
public class StressTtyTest {

    // Several methods to give the JIT plenty to compile.
    static long compute1(long x) { return x * x + x; }
    static long compute2(long x) { return (x ^ (x >> 3)) * 6364136223846793005L + 1442695040888963407L; }
    static String format(long x)  { return Long.toHexString(x); }
    static boolean isEven(long x) { return (x & 1L) == 0; }

    /** Deliberately megamorphic call site (3+ implementors). */
    interface Transform { long apply(long x); }
    static final Transform[] TRANSFORMS = {
        x -> x * x,
        x -> x + 0xDEADBEEFL,
        x -> x ^ (x >>> 16),
        x -> Long.reverse(x),
    };

    public static void main(String[] args) throws InterruptedException {

        System.out.println("[StressTtyTest] phase 1: warm up JIT");

        long sum = 0;
        // Phase 1: drive tiered compilation
        for (int i = 0; i < 500_000; i++) {
            sum += compute1(i);
            sum += compute2(i);
            sum += isEven(i) ? i : -i;
            sum += TRANSFORMS[i & 3].apply(i);
        }
        // Force a string-heavy path so String methods get compiled at tier 4.
        StringBuilder sb = new StringBuilder(64);
        for (int i = 0; i < 50_000; i++) {
            sb.setLength(0);
            sb.append(format(sum + i));
        }

        System.out.println("[StressTtyTest] phase 1 done, sum=" + sum);

        // Let the JIT emit all pending compilation events.
        Thread.sleep(300);

        System.out.println("[StressTtyTest] phase 2: stress concurrent access");

        // Phase 2: multiple threads all writing through tty simultaneously.
        // The hook's mutex should serialise them cleanly.
        Thread[] threads = new Thread[4];
        for (int t = 0; t < threads.length; t++) {
            final int tid = t;
            threads[t] = new Thread(() -> {
                long s = 0;
                for (int i = 0; i < 200_000; i++) {
                    s += compute2(i * (tid + 1L));
                    s += TRANSFORMS[(i + tid) & 3].apply(i);
                }
                System.out.println("[StressTtyTest] thread " + tid + " done, s=" + s);
            }, "stress-" + t);
            threads[t].start();
        }
        for (Thread th : threads) th.join();

        Thread.sleep(200);
        System.out.println("[StressTtyTest] all done");
    }
}
