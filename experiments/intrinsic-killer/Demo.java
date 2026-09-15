/**
 * intrinsic-killer demo: with the agent active, C2's hardware `fsqrt`
 * intrinsic for Math.sqrt is vetoed — peak code calls the portable fdlibm
 * implementation instead.
 *
 * Run WITHOUT the agent for the baseline comparison (make baseline).
 *
 * Assertions:
 *   1. agent denied at least one is_intrinsic_supported call (patch live)
 *   2. semantics unchanged (Math.sqrt == StrictMath.sqrt bit-for-bit)
 *   3. peak loop runs at > 5 ns/op  (hardware intrinsic would be ~1-4 ns/op
 *      on any Apple-silicon Mac; fdlibm Java code is typically 10-60 ns/op)
 */
public class Demo {
    static native long deniedIntrinsics();

    static double work(int n) {
        double s = 0;
        for (int i = 1; i <= n; i++) s += Math.sqrt(i);
        return s;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("intrinsic-killer demo");

        // Warm up until C2 (re)compiles with the patch live — the agent
        // increments its denial counter from inside the compiler thread.
        double sink = 0;
        long deadline = System.currentTimeMillis() + 15_000;
        while (deniedIntrinsics() == 0 && System.currentTimeMillis() < deadline)
            sink += work(50_000);

        long denied = deniedIntrinsics();
        System.out.println("is_intrinsic_supported vetoes so far: " + denied);

        // Peak timing (fdlibm path, no fsqrt intrinsic)
        long t0 = System.nanoTime();
        final int N = 20_000_000;
        for (int i = 0; i < N; i++) sink += Math.sqrt(i + 1);
        long dt = System.nanoTime() - t0;
        double nsPerOp = (double) dt / N;
        System.out.printf("peak sqrt: %.1f ns/op (>5 ns/op = no hardware intrinsic)%n", nsPerOp);

        // Semantics must be bit-identical regardless of the hack
        boolean same = true;
        for (int i = 1; i < 100_000 && same; i++)
            same = Double.doubleToRawLongBits(Math.sqrt(i))
                 == Double.doubleToRawLongBits(StrictMath.sqrt(i));
        System.out.println("results bit-identical (Math.sqrt vs StrictMath.sqrt): " + same);

        boolean pass = denied > 0 && same && nsPerOp > 5.0;
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}