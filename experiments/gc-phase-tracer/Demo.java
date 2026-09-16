import java.lang.management.GarbageCollectorMXBean;
import java.lang.management.ManagementFactory;

/**
 * gc-phase-tracer demo: trigger explicit GC and allocation pressure, then show
 * that the native tracer observed G1 heap/VM-op entry points.
 */
public class Demo {

    static native long vmopYoungCalls();
    static native long vmopFullCalls();

    private static long gcCounts() {
        long sum = 0;
        for (GarbageCollectorMXBean gc : ManagementFactory.getGarbageCollectorMXBeans()) {
            long c = gc.getCollectionCount();
            if (c > 0) sum += c;
        }
        return sum;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("gc-phase-tracer demo");

        byte[][] junk = new byte[24][];
        for (int i = 0; i < junk.length; i++) {
            junk[i] = new byte[1024 * 1024];
        }
        junk = null;

        long before = gcCounts();
        System.gc();
        Thread.sleep(1500);
        long after = gcCounts();

        long vmopYoung = vmopYoungCalls();
        long vmopFull = vmopFullCalls();

        System.out.println("GC collections before trigger: " + before);
        System.out.println("GC collections after trigger:  " + after);
        System.out.println("GC-PHASE-TRACER vmopYoung=" + vmopYoung
                           + " vmopFull=" + vmopFull);

        boolean pass = after >= before && (vmopYoung + vmopFull) >= 1;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}