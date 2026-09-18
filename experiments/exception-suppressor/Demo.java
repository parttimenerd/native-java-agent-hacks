public class Demo {

    // Must match k_count in injector.cpp
    static final int EXPECTED_SUPPRESSIONS = 5;

    public static void main(String[] args) throws Exception {
        System.out.println("exception-suppressor demo");
        System.out.println("Injector will fire " + EXPECTED_SUPPRESSIONS +
                           " different exception types via JVMTI StopThread.");
        System.out.println("All must be suppressed for DEMO-PASS.");
        System.out.println();

        Thread victim = new Thread(() -> {
            System.out.println("[victim] running — awaiting async exception injections...");
            // 0.6s start delay + 5 injections * 0.4s gap + 0.5s buffer = ~3.6s
            long deadline = System.currentTimeMillis() + 4000;
            while (System.currentTimeMillis() < deadline) {
                try {
                    Thread.sleep(100);
                } catch (InterruptedException e) {
                    // StopThread sets the interrupt flag on JDK 25 as a side-effect; clear and continue.
                    Thread.interrupted();
                    continue;
                } catch (Throwable t) {
                    System.out.println("DEMO-FAIL: victim caught " + t.getClass().getName() +
                                       " — suppressor did not intercept it");
                    System.exit(1);
                }
            }
            System.out.println("[victim] survived all injections");
            System.out.println("DEMO-PASS");
        }, "victim");

        victim.start();
        victim.join();
    }
}
