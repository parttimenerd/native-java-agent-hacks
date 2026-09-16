import java.lang.management.GarbageCollectorMXBean;
import java.lang.management.ManagementFactory;

/**
 * system-gc-interceptor demo: prove that Method* entry patching can intercept
 * Java-level System.gc() / Runtime.gc() without using debugger APIs or bytecode
 * changes. Run with -Xint so interpreter dispatch consults the patched entries.
 */
public class Demo {

    static native long systemGcCalls();
    static native long runtimeGcCalls();

    private static long gcCounts() {
        long sum = 0;
        for (GarbageCollectorMXBean gc : ManagementFactory.getGarbageCollectorMXBeans()) {
            long c = gc.getCollectionCount();
            if (c > 0) sum += c;
        }
        return sum;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("system-gc-interceptor demo (-Xint)");

        long before = gcCounts();
        System.gc();
        Runtime.getRuntime().gc();
        Thread.sleep(500);
        long after = gcCounts();

        long systemCalls = systemGcCalls();
        long runtimeCalls = runtimeGcCalls();

        System.out.println("GC collections before calls: " + before);
        System.out.println("GC collections after calls:  " + after);
        System.out.println("SYSTEM-GC-INTERCEPTOR systemCalls=" + systemCalls
                           + " runtimeCalls=" + runtimeCalls);

        boolean pass = systemCalls == 1 && runtimeCalls == 1 && after == before;
        System.out.println();
        System.out.println(pass
                ? "DEMO-PASS (System.gc and Runtime.gc intercepted, zero collections ran)"
                : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}