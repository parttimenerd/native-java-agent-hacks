import java.util.Arrays;

public class Demo {

    static native String gcSummary();

    private static void churn() {
        byte[][] blocks = new byte[48][];
        for (int i = 0; i < blocks.length; i++) {
            blocks[i] = new byte[1024 * 1024];
        }
        Arrays.fill(blocks, null);
    }

    public static void main(String[] args) throws Exception {
        System.out.println("gc-cause-logger demo");
        for (int i = 0; i < 3; i++) {
            churn();
            System.gc();
            Thread.sleep(150);
        }

        String summary = gcSummary();
        System.out.println("GC-SUMMARY " + summary);

        boolean pass = summary.contains("collectors=") && summary.contains("totalCount=");
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) {
            System.exit(1);
        }
    }
}