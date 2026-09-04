public class ThreadNamer {
    public static void main(String[] args) throws Exception {
        System.out.println("=== ThreadNamer demo ===");
        System.out.println("(JavaThread::name() returns a new random name on every call)");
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

        // Print getAllStackTraces() three times — names change each time
        for (int round = 1; round <= 3; round++) {
            System.out.println("--- round " + round + " ---");
            for (Thread t : Thread.getAllStackTraces().keySet()) {
                // Thread.getName() reads the Java field — unaffected by the patch
                // The C++ name() path is what jstack/JConsole/JVMTI see
                System.out.printf("  Java name: %-20s%n", t.getName());
            }
            System.out.println();
            Thread.sleep(300);
        }

        System.out.println("Run: jcmd " + ProcessHandle.current().pid()
            + " Thread.print   to see random names in the JVM thread dump");
        System.out.println("(sleeping 10s for you to attach jstack / JConsole)");
        Thread.sleep(10_000);

        for (Thread w : workers) w.interrupt();
        System.out.println("=== Done ===");
    }
}
