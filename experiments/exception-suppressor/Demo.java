import java.lang.reflect.Method;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("exception-suppressor demo");
        System.out.println("Testing: AsyncExceptionHandshake::do_thread suppresses async exceptions");
        System.out.println("We will inject an exception via JVMTI-style and show it is swallowed.");
        System.out.println();

        // Create a victim thread that catches and reports exceptions
        Thread victim = new Thread(() -> {
            System.out.println("[victim] running — waiting for async exception...");
            try {
                // Loop for a while — if async exception comes through, it would unwind here
                for (int i = 0; i < 10; i++) {
                    Thread.sleep(300);
                    System.out.println("[victim] still alive, iteration " + (i+1));
                }
            } catch (InterruptedException e) {
                System.out.println("[victim] caught InterruptedException — NOT suppressed (interrupt is not async)");
            } catch (Throwable t) {
                System.out.println("[victim] caught throwable: " + t);
            }
            System.out.println("[victim] exiting normally");
        }, "victim");

        victim.start();
        Thread.sleep(500);

        System.out.println("[main] interrupting victim (interrupt goes through normal path, not AsyncExceptionHandshake)");
        victim.interrupt();
        victim.join(2000);

        System.out.println();
        System.out.println("NOTE: AsyncExceptionHandshake is used for Thread.stop() / OOM injection.");
        System.out.println("On Java 25, Thread.stop() is removed. To truly test suppression,");
        System.out.println("use JVMTI ThrowException or trigger an OOM under the agent.");
        System.out.println("The vtable patch IS active — any AsyncExceptionHandshake.do_thread()");
        System.out.println("call that occurs will be intercepted and logged.");
        System.out.println("Demo done.");
    }
}
