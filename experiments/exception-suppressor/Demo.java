public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("exception-suppressor demo");
        System.out.println();

        // Victim loops forever. Without the suppressor it would die from the
        // RuntimeException injected by the injector agent via JVMTI ThrowException.
        // With the suppressor active, the exception is swallowed and the victim
        // keeps running, prints the success marker, and exits cleanly.
        Thread victim = new Thread(() -> {
            System.out.println("[victim] running — will be hit by JVMTI ThrowException in ~600 ms");
            try {
                for (int i = 0; i < 20; i++) {
                    Thread.sleep(200);
                    System.out.println("[victim] still alive, iteration " + (i + 1));
                }
            } catch (InterruptedException e) {
                System.out.println("[victim] interrupted (not the async path)");
            } catch (Throwable t) {
                System.out.println("DEMO-FAIL: victim caught " + t + " — suppressor did not work");
                System.exit(1);
            }
            System.out.println("[victim] survived all iterations — async exception was suppressed");
            System.out.println("DEMO-PASS");
        }, "victim");

        victim.start();
        victim.join();
    }
}
