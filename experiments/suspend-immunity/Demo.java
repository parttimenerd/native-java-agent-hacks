import java.util.concurrent.atomic.AtomicLong;

/**
 * suspend-immunity demo.
 *
 * Two spinning worker threads.  One is marked immune by the agent; the other
 * is left normal.  We JVMTI-suspend both from the main thread and then check
 * which counter kept advancing while "suspended".
 *
 * Expected:
 *   - suspend(normal) returns JVMTI_ERROR_NONE and its counter freezes
 *   - suspend(immune) is silently dropped by the agent: the immune thread's
 *     counter keeps advancing.  The JVM reports the no-op to the caller as
 *     JVMTI_ERROR_THREAD_SUSPENDED (see README "Limitations").
 */
public class Demo {
    static native void makeImmune(Thread t);
    static native void clearImmunity();
    static native int  suspendOther(Thread t);
    static native int  resumeOther(Thread t);

    static final class Worker extends Thread {
        final AtomicLong counter = new AtomicLong();
        Worker(String name) { super(name); setDaemon(true); }
        @Override public void run() {
            while (!isInterrupted()) counter.incrementAndGet();
        }
    }

    public static void main(String[] args) throws Exception {
        System.out.println("suspend-immunity demo");
        Worker immune = new Worker("immune-thread");
        Worker normal = new Worker("normal-thread");
        immune.start();
        normal.start();
        Thread.sleep(100);

        makeImmune(immune);

        long iStart = immune.counter.get();
        long nStart = normal.counter.get();

        int e1 = suspendOther(immune);
        int e2 = suspendOther(normal);
        System.out.println("SuspendThread(immune) -> " + errName(e1)
            + "  — handshake dropped; the thread was never suspended");
        System.out.println("SuspendThread(normal) -> " + errName(e2));

        // Let any post-handshake in-flight increments settle, then snapshot.
        Thread.sleep(30);
        long i1 = immune.counter.get();
        long n1 = normal.counter.get();

        Thread.sleep(150);   // both threads are supposedly suspended now

        long i2 = immune.counter.get();
        long n2 = normal.counter.get();

        int r1 = resumeOther(immune);
        int r2 = resumeOther(normal);
        System.out.println("ResumeThread(immune)  -> " + errName(r1)
            + "  — it was never actually suspended");
        System.out.println("ResumeThread(normal)  -> " + errName(r2));

        immune.interrupt();
        normal.interrupt();
        immune.join();
        normal.join();
        clearImmunity();

        boolean immuneKeptRunning = i2 > i1;
        boolean normalFrozen      = n2 == n1;

        System.out.println();
        System.out.println("immune thread: " + i1 + " -> " + i2
            + "  advances=" + (i2 - i1) + "  kept running: " + immuneKeptRunning);
        System.out.println("normal thread: " + n1 + " -> " + n2
            + "  advances=" + (n2 - n1) + "  frozen: " + normalFrozen);
        System.out.println("(immune thread did " + (iStart) + " iterations before \"suspension\")");

        if (e2 == 0 && r2 == 0 && immuneKeptRunning && normalFrozen) {
            System.out.println("DEMO-PASS");
        } else {
            System.out.println("DEMO-FAIL");
            System.exit(1);
        }
    }

    static String errName(int e) {
        switch (e) {
            case 0:  return "JVMTI_ERROR_NONE(0)";
            case 13: return "JVMTI_ERROR_THREAD_NOT_SUSPENDED(13)";
            case 14: return "JVMTI_ERROR_THREAD_SUSPENDED(14)";
            case 15: return "JVMTI_ERROR_THREAD_NOT_ALIVE(15)";
            case 99: return "JVMTI_ERROR_MUST_POSSESS_CAPABILITY(99)";
            default: return "jvmti error " + e;
        }
    }
}