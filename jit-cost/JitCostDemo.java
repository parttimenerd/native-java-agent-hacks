public class JitCostDemo {
    static int work(int x) {
        int s = 0;
        for (int i = 0; i < x; i++) s += (i * i) ^ (s >>> 3);
        return s;
    }

    static int fib(int n) {
        return n < 2 ? n : fib(n - 1) + fib(n - 2);
    }

    public static void main(String[] args) {
        long t = 0;
        for (int i = 0; i < 300000; i++) t += work(i & 127);
        t += fib(20);
        System.out.println("JitCostDemo done " + t);
    }
}
