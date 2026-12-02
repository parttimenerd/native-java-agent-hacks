import java.util.concurrent.atomic.AtomicInteger;

public class InterruptDemo {
    public static void main(String[] args) throws Exception {
        AtomicInteger exceptions = new AtomicInteger(0);

        Thread target = new Thread(() -> {
            long deadline = System.currentTimeMillis() + 2000;
            while (System.currentTimeMillis() < deadline) {
                try {
                    Thread.sleep(50);
                } catch (InterruptedException e) {
                    exceptions.incrementAndGet();
                    System.out.println("DEMO-FAIL: InterruptedException not suppressed");
                    System.exit(1);
                }
                if (Thread.interrupted()) {
                    System.out.println("DEMO-FAIL: interrupt flag was set (not suppressed)");
                    System.exit(1);
                }
            }
        }, "target");
        target.start();

        // Fire 5 interrupts while the agent is active
        for (int i = 0; i < 5; i++) {
            Thread.sleep(100);
            target.interrupt();
            System.out.println("interrupt " + (i + 1) + " fired");
        }

        target.join();
        System.out.println("INTERRUPT-SUPPRESSOR-DONE");
    }
}
