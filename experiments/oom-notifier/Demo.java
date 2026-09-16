import java.util.ArrayList;
import java.util.List;

public class Demo {

    static native long oomCount();

    private static final List<byte[]> BLOCKS = new ArrayList<>();

    public static void main(String[] args) throws Exception {
        System.out.println("oom-notifier demo");
        try {
            while (true) {
                BLOCKS.add(new byte[1024 * 1024]);
            }
        } catch (OutOfMemoryError oom) {
            BLOCKS.clear();
            System.out.println("caught expected OOME: " + oom.getClass().getName());
        }

        System.gc();
        Thread.sleep(250);
        long count = oomCount();
        System.out.println("OOM-NOTIFIER count=" + count);
        boolean pass = count >= 1;
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}