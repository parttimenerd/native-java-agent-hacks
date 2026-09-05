public class ThreadNamer {
    public static void main(String[] args) throws Exception {
        System.out.println("=== ThreadNamer demo ===");
        System.out.println("Layer 1: JavaThread::name() vtable patch (jstack/JConsole/JFR)");
        System.out.println("Layer 2: Thread.name field update (Thread.getName())");
        System.out.println();

        // Spin up a few threads so there's something interesting to observe
        Thread[] workers = new Thread[4];
        for (int i = 0; i < workers.length; i++) {
            final int n = i;
            workers[i] = new Thread(() -> {
                try { Thread.sleep(3000); } catch (InterruptedException e) {}
            }, "worker-" + n);
            workers[i].start();
        }

        Thread.sleep(200);  // let ThreadStart fire so workers get patched

        // Print Thread.getName() — reads the Java name field updated by Layer 2
        System.out.println("--- Thread.getName() after patching ---");
        for (Thread t : Thread.getAllStackTraces().keySet()) {
            System.out.printf("  %-20s → %s%n",
                t.getClass().getSimpleName(), t.getName());
        }
        System.out.println();

        System.out.println("Run: jcmd " + ProcessHandle.current().pid()
            + " Thread.print   to see random names in the JVM thread dump");

        for (Thread w : workers) w.interrupt();
        for (Thread w : workers) w.join();
        System.out.println("=== Done ===");
    }
}
