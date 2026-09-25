public class Demo {
    public static void main(String[] args) {
        System.out.println("allocation-tracker demo starting...");
        // Fast path: small-object churn forces thread-local TLAB refills
        // (observed via G1CollectedHeap::allocate_new_tlab).
        byte[][] arrays = new byte[1000][];
        for (int i = 0; i < 1000; i++) {
            arrays[i] = new byte[8192];  // 8MB total
        }
        // Slow path: humongous arrays (>= 1/2 G1 region size) bypass TLABs
        // and go through G1CollectedHeap::mem_allocate.
        byte[][] huge = new byte[4][];
        for (int i = 0; i < 4; i++) {
            huge[i] = new byte[4 * 1024 * 1024];  // 16MB total, 4 humongous allocs
        }
        System.out.println("PASS: allocation-tracker demo completed");
    }
}
