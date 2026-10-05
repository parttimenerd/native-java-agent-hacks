/**
 * TtyDemo: triggers JVM diagnostic output that flows through tty.
 *
 * Run with:
 *   java -agentpath:.../libtty_hijack.dylib \
 *        -XX:+PrintCompilation \
 *        -XX:+PrintGC \
 *        -cp . TtyDemo
 *
 * Without the agent:  lines go to stderr undecorated.
 * With the agent:     every tty write gets a yellow [TTY-HIJACK] prefix.
 * Normal System.out/System.err are unaffected — they bypass tty entirely.
 */
public class TtyDemo {
    public static void main(String[] args) throws Exception {
        System.out.println("=== TtyDemo starting ===");
        System.out.println("(System.out lines bypass tty — no prefix expected)");

        // Trigger PrintGC output through tty
        System.gc();
        System.gc();

        // Warm a hot loop until JIT kicks in (triggers PrintCompilation through tty)
        long sum = 0;
        for (int i = 0; i < 500_000; i++) sum += hotMethod(i);
        System.out.println("sum=" + sum);

        // Give JIT a moment to flush compilation log
        Thread.sleep(300);

        System.gc();
        System.out.println("=== TtyDemo done ===");
    }

    static long hotMethod(int x) {
        return x * x + x;
    }
}
