/**
 * GcLogTest — demonstrates and verifies which JVM diagnostic streams
 * are captured by tty-compressor and which are not.
 *
 * Background
 * ----------
 * tty-compressor hooks defaultStream::write, which is the underlying
 * sink for HotSpot's internal `tty` global.  Only output explicitly
 * routed through that stream is captured.
 *
 * CAPTURED (goes through tty / defaultStream):
 *   -XX:+PrintCompilation          — one line per JIT-compiled method
 *   -XX:+PrintDeoptimizationDetails — deoptimisation events
 *   -XX:+PrintInlining              — inlining decisions
 *   -Xlog:<tag>*::tty[:<decorators>] — any Unified-Logging output
 *                                       explicitly routed to the `tty`
 *                                       output destination
 *   SIGQUIT / kill -3               — thread dumps written via tty
 *
 * NOT CAPTURED (bypasses defaultStream):
 *   -Xlog:gc                        — UL to stdout (jio_fprintf path)
 *   -Xlog:gc::stderr                — UL to stderr (direct write, not tty)
 *   System.out / System.err         — Java-level streams, bypass tty entirely
 *   -XX:+PrintGCDetails             — deprecated / removed in JDK 14+
 *
 * Usage examples (run from the project directory):
 *
 *   # 1. PrintCompilation only — tty output captured
 *   java -agentpath:$PWD/libtty_compressor.dylib=verbose \
 *        -XX:+PrintCompilation -Xlog:disable \
 *        -cp . GcLogTest
 *
 *   # 2. GC UL to tty — GC events also captured
 *   java -agentpath:$PWD/libtty_compressor.dylib=verbose \
 *        -XX:+PrintCompilation \
 *        -Xlog:gc*::tty:uptime,level,tags \
 *        -cp . GcLogTest
 *
 *   # 3. GC UL to stderr — GC events NOT captured (prints to stderr but
 *   #    bypasses tty), only compile events appear in the gz.
 *   java -agentpath:$PWD/libtty_compressor.dylib=verbose \
 *        -XX:+PrintCompilation \
 *        -Xlog:gc::stderr \
 *        -cp . GcLogTest
 *
 *   # 4. All UL to tty (everything captured)
 *   java -agentpath:$PWD/libtty_compressor.dylib=verbose \
 *        -Xlog:all::tty:uptime,level,tags \
 *        -cp . GcLogTest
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

        // Phase 2: trigger GC cycles.
        // Without -Xlog:gc::tty these lines will NOT appear in the gz.
        // With    -Xlog:gc::tty they WILL appear.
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

        // Phase 4: class loading stress (TraceClassLoading also goes through tty)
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
