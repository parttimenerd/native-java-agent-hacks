import java.util.concurrent.*;

public class ClockSkewDemo {
    public static void main(String[] args) throws Exception {
        System.out.println("ClockSkewDemo start");
        long t0 = System.currentTimeMillis();
        for (int i = 0; i < 5; i++) {
            Thread.sleep(100);
            long t = System.currentTimeMillis();
            System.out.printf("sample %d: currentTimeMillis=%d delta=%d%n",
                i, t, t - t0);
        }
        ScheduledExecutorService sched = Executors.newSingleThreadScheduledExecutor();
        long schedStart = System.currentTimeMillis();
        sched.schedule(() -> {
            long elapsed = System.currentTimeMillis() - schedStart;
            System.out.println("scheduled task fired, skewed elapsed=" + elapsed);
        }, 500, TimeUnit.MILLISECONDS);
        Thread.sleep(200);
        sched.shutdown();
        System.out.println("ClockSkewDemo done");
    }
}
