public class Demo {
    public static void main(String[] args) {
        System.out.println("class-spy demo starting...");

        // Create some objects to load classes
        for (int i = 0; i < 10; i++) {
            Object obj = new Object();
            String s = obj.toString();
        }

        System.out.println("PASS: class-spy demo completed");
    }
}
