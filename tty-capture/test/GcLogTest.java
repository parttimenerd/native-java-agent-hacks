/**
 * GcLogTest — workload for checking which JVM diagnostic streams the
 * tty-capture agents see: JIT compilation, a few System.gc() cycles,
 * a megamorphic call site and some class loading.
 *
 * Through tty (defaultStream) — always captured:
 *   -XX:+PrintCompilation, -XX:+UnlockDiagnosticVMOptions -XX:+PrintInlining,
 *   SIGQUIT / kill -3 thread dumps
 *
 * Unified Logging (-Xlog) to stdout/stderr — captured only with capture_ul:
 *   -Xlog:gc, -Xlog:gc:stderr, ...
 *   (UL has no "tty" output; -Xlog:gc::tty is rejected by the JVM, and
 *   -Xlog:gc:tty writes a FILE named "tty".)
 *
 * Never captured: System.out / System.err (Java streams), -Xlog file outputs.
 *
 * Examples (build/ holds the agents and this class):
 *   java -agentpath:$PWD/build/libtty_compressor.so=verbose \
 *        -XX:+PrintCompilation -cp build GcLogTest            # JIT lines only
 *   java -agentpath:$PWD/build/libtty_compressor.so=verbose,capture_ul \
 *        -XX:+PrintCompilation -Xlog:gc -cp build GcLogTest   # JIT + GC lines
 */
public class GcLogTest {

    // --- workload helpers -------------------------------------------------

    /** Allocates enough short-lived objects to reliably trigger minor GC. */
    static long generateGarbage(int iterations) {
        long sum = 0;
        for (int i = 0; i < iterations; i++) {
            // Each allocation is a short-lived byte array (~1 KB)
            byte[] trash = new byte[1024];
            trash[0] = (byte) i;
            sum += trash[0];
        }
        return sum;
    }

    /** Hot loop — gets JIT-compiled quickly. */
    static long hotCompute(int n) {
        long acc = 0;
        for (int i = 0; i < n; i++) {
            acc += i * 6364136223846793005L ^ (acc >>> 33);
        }
        return acc;
    }

    /** Polymorphic call site — forces megamorphic inline cache, then deopt. */
    interface Fn { long call(long x); }
    static long poly(Fn[] fns, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) s += fns[i & 3].call(i);
        return s;
    }

    // --- main -------------------------------------------------------------

    public static void main(String[] args) throws Exception {

        System.out.println("=== GcLogTest start ===");
        System.out.println("(System.out is never captured by tty-compressor)");

        // Phase 1: trigger JIT compilation (→ goes through tty)
        System.out.println("--- Phase 1: JIT warm-up ---");
        long sum = 0;
        for (int i = 0; i < 3; i++) {
            sum += hotCompute(500_000);
        }
        System.out.println("hotCompute sum=" + sum);
        Thread.sleep(150);  // let JIT log flush

        // Phase 2: trigger GC cycles (-Xlog:gc lines; captured with capture_ul).
        System.out.println("--- Phase 2: GC pressure ---");
        long waste = 0;
        for (int round = 0; round < 5; round++) {
            waste += generateGarbage(2000);
            System.gc();  // explicit GC — makes GC log easier to reason about
        }
        System.out.println("garbage sum=" + waste);
        Thread.sleep(200);

        // Phase 3: polymorphic + deopt path
        System.out.println("--- Phase 3: polymorphic dispatch ---");
        Fn[] fns = {
            x -> x * x,
            x -> x + 0xDEADBEEFL,
            x -> x ^ (x >>> 16),
            x -> Long.bitCount(x),
        };
        long polySum = poly(fns, 300_000);
        System.out.println("poly sum=" + polySum);
        Thread.sleep(150);

        // Phase 4: class loading
        System.out.println("--- Phase 4: class loading ---");
        ClassLoader cl = GcLogTest.class.getClassLoader();
        int loaded = 0;
        for (String name : new String[]{
                "java.util.ArrayList", "java.util.LinkedList",
                "java.util.HashMap", "java.util.TreeMap",
                "java.util.concurrent.ConcurrentHashMap"}) {
            try {
                Class.forName(name, true, cl);
                loaded++;
            } catch (ClassNotFoundException ignored) {}
        }
        System.out.println("classes loaded=" + loaded);

        System.out.println("=== GcLogTest done ===");
        System.out.println("(Check the gz file — only tty-routed output appears)");
    }
}
