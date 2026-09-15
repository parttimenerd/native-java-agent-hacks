/** Standalone baseline: same sqrt loop WITHOUT the agent — hardware
 *  fsqrt intrinsic active.  Run via `make baseline`. */
public class Baseline {
    static double work(int n) {
        double s = 0;
        for (int i = 1; i <= n; i++) s += Math.sqrt(i);
        return s;
    }

    public static void main(String[] args) {
        double sink = 0;
        for (int k = 0; k < 4000; k++) sink += work(50_000);   // warm to C2
        long t0 = System.nanoTime();
        final int N = 20_000_000;
        for (int i = 0; i < N; i++) sink += Math.sqrt(i + 1);
        long dt = System.nanoTime() - t0;
        System.out.printf("baseline (hardware fsqrt intrinsic): %.1f ns/op  [sink=%.0f]%n",
                          (double) dt / N, sink);
    }
}