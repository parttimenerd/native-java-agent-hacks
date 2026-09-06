public class Demo {
    public static void main(String[] args) {
        System.out.println("barrier-spy demo starting...");

        // Create arrays and assign references to trigger write barriers
        Object[] arr = new Object[1000];
        for (int i = 0; i < arr.length; i++) {
            arr[i] = new Object();
        }

        // More writes to trigger barriers
        for (int i = 0; i < 100; i++) {
            Object[] arr2 = new Object[100];
            for (int j = 0; j < arr2.length; j++) {
                arr2[j] = new Object();
            }
        }

        System.out.println("PASS: barrier-spy demo completed (note: expect ~10-20% slowdown)");
    }
}
