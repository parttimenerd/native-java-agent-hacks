public class Test {
    public static void main(String[] args) throws Exception {
        // Force some GC and compilation output after agent is installed
        System.gc();
        System.gc();

        // Warm up a method until it JIT-compiles
        long sum = 0;
        for (int i = 0; i < 100_000; i++) sum += i;
        System.out.println("sum=" + sum);

        // Give JIT a moment to emit compilation events via tty
        Thread.sleep(200);

        System.gc();
        System.out.println("done");
    }
}
