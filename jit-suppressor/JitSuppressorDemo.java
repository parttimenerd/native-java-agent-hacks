public class JitSuppressorDemo {
    static int hotMethod(int x) {
        return x * x + x;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("JitSuppressorDemo start");
        long sum = 0;
        for (int i = 0; i < 100_000; i++) sum += hotMethod(i);
        System.out.println("warmup sum=" + sum);

        JitSuppressor.suppress("JitSuppressorDemo");
        System.out.println("suppressed: " + JitSuppressor.isSuppressed("JitSuppressorDemo"));

        for (int i = 0; i < 100_000; i++) sum += hotMethod(i);
        System.out.println("post-suppress sum=" + sum);

        JitSuppressor.allow("JitSuppressorDemo");
        System.out.println("re-allowed: " + !JitSuppressor.isSuppressed("JitSuppressorDemo"));
        System.out.println("JitSuppressorDemo done");
    }
}
