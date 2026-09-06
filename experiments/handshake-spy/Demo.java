public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("handshake-spy demo starting...");

        // Create and run threads to trigger handshakes
        Thread t = new Thread(() -> {
            try {
                Thread.sleep(100);
            } catch (InterruptedException e) {
                e.printStackTrace();
            }
        });
        t.start();
        t.join();

        System.out.println("PASS: handshake-spy demo completed");
    }
}
