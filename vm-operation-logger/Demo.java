public class Demo {
    public static void main(String[] args) {
        System.out.println("vm-operation-logger demo starting...");
        System.gc();  // Trigger a GC which is a VM operation
        System.out.println("PASS: vm-operation-logger demo completed");
    }
}
