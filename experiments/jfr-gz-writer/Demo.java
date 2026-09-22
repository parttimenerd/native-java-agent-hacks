public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("jfr-gz-writer demo");

        // Workload: keep the JVM busy so JFR has events to record.
        long sink = 0;
        long end = System.currentTimeMillis() + 2500;
        while (System.currentTimeMillis() < end) {
            for (int i = 0; i < 100_000; i++) sink += i;
            Thread.sleep(10);
        }
        System.out.println("load done sink=" + sink);
        System.out.println("DEMO-PASS");
        // Return normally — JFR flush and agent cleanup happen during JVM shutdown.
    }
}
