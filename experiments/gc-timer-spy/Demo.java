public class Demo {
    public static void main(String[] args) {
        System.out.println("gc-timer-spy demo starting...");

        // Trigger some allocations and GCs to exercise GCTimer
        for (int i = 0; i < 3; i++) {
            byte[] arr = new byte[10 * 1024 * 1024];  // 10MB
            System.gc();
        }

        System.out.println("PASS: gc-timer-spy demo completed");
    }
}
