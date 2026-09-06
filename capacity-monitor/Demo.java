public class Demo {
    public static void main(String[] args) {
        System.out.println("capacity-monitor demo starting...");
        Runtime runtime = Runtime.getRuntime();
        long capacity = runtime.totalMemory();
        System.out.println("Total memory: " + capacity);
        System.out.println("PASS: capacity-monitor demo completed");
    }
}
