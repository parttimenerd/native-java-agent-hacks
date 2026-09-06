public class Demo {
    // Some methods to trigger JIT compilation
    static long fib(int n) {
        if (n <= 1) return n;
        return fib(n - 1) + fib(n - 2);
    }

    static long sumLoop(int n) {
        long s = 0;
        for (int i = 0; i < n; i++) s += i;
        return s;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("JIT Logger Demo — warming up methods to trigger C2 compilation");
        // Run enough iterations to trigger C2 (tier 4) compilation
        for (int i = 0; i < 15000; i++) {
            sumLoop(1000);
        }
        System.out.println("sumLoop result: " + sumLoop(1000));
        // fib triggers recursive inlining decisions
        for (int i = 0; i < 5000; i++) {
            fib(20);
        }
        System.out.println("fib(20) = " + fib(20));
        System.out.println("Done — check [jit-logger] lines above for compilations");
    }
}
