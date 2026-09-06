public class Demo {
    public static void main(String[] args) {
        System.out.println("thread-activity-logger demo starting...");
        Thread t1 = new Thread(() -> {
            System.out.println("Worker thread running");
        });
        t1.start();
        try {
            t1.join();
        } catch (InterruptedException e) {
            e.printStackTrace();
        }
        System.out.println("PASS: thread-activity-logger demo completed");
    }
}
