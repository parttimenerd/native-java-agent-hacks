public class Demo {
    public static void main(String[] args) {
        System.out.println("allocation-tracker demo starting...");
        // Allocate memory to trigger the agent
        byte[][] arrays = new byte[1000][];
        for (int i = 0; i < 1000; i++) {
            arrays[i] = new byte[8192];  // 8MB total
        }
        System.out.println("PASS: allocation-tracker demo completed");
    }
}
