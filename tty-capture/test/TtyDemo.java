/**
 * TtyDemo: produces a steady trickle of tty output (JIT compilation lines)
 * for the live WebSocket demo:
 *
 *   make -C tty-capture demo-ws     # then open http://localhost:7655
 *
 * System.out / System.err lines bypass tty and are not streamed.
 */
public class TtyDemo {
    public static void main(String[] args) throws Exception {
        System.out.println("=== TtyDemo starting ===");
        System.out.println("(System.out lines bypass tty — no prefix expected)");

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
