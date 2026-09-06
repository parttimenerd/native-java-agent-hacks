import java.util.ArrayList;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("heap-watermark-cmd demo");
        System.out.println("Patches VM_GC_Operation::doit_epilogue (slot 2)");
        System.out.println("Fires a shell command when heap usage exceeds the watermark after GC.");
        System.out.println();

        Runtime rt = Runtime.getRuntime();

        System.out.printf("Heap: max=%.0fMB%n", rt.maxMemory() / 1e6);

        // Phase 1: allocate until we're comfortably over watermark
        System.out.println("Allocating objects to push heap usage up...");
        ArrayList<byte[]> hold = new ArrayList<>();
        for (int i = 0; i < 20; i++) {
            hold.add(new byte[1024 * 1024]);  // 1 MB each
            long used = rt.totalMemory() - rt.freeMemory();
            long max  = rt.maxMemory();
            System.out.printf("  allocated %dMB total, heap %.0f%% used%n",
                i + 1, 100.0 * used / max);
        }

        // Phase 2: trigger a GC — this calls doit_epilogue which checks watermark
        System.out.println("Triggering GC via System.gc()...");
        System.gc();
        Thread.sleep(200);

        // Phase 3: trigger another GC with higher load
        System.out.println("Triggering second GC...");
        hold.add(new byte[4 * 1024 * 1024]);
        System.gc();
        Thread.sleep(200);

        System.out.println();
        System.out.println("Check stderr for [heap-watermark-cmd] lines.");
        System.out.println("If watermark was exceeded: FIRING log + command output appear.");
        System.out.println("Demo done.");

        hold.clear();
    }
}
