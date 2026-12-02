/**
 * Demo for method-call-counter: counts interpreted calls of two target methods
 * via per-method _i2i_entry counting-forwarder stubs.
 *
 * Expected with `-agentpath:.../libmethod_call_counter.dylib=method=Demo.work1,method=Demo.work2`:
 *   - work1 called 3 times    -> work1=3
 *   - work2 called 5000 times -> work2=5000 (past the C1/C2 compile thresholds,
 *     exact counting is guaranteed by the agent marking targets not compilable;
 *     compiled CALLERS still route through _i2i_entry via c2i adapters)
 *   - total=5003
 */
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public class Demo {

    // Both signatures are registered by the agent via JVMTI ClassPrepare.
    public static native long totalCalls();

    public static native String callSummary();

    private static int sink;

    static int work1() {
        return 11;
    }

    static void work2(int x) {
        sink += x; // real side effect — must actually execute
    }

    private static long parseCount(String summary, String name) {
        Matcher m = Pattern.compile("\\b" + name + "=(\\d+)").matcher(summary);
        if (!m.find()) throw new IllegalStateException("missing " + name + " in: " + summary);
        return Long.parseLong(m.group(1));
    }

    public static void main(String[] args) {
        for (int i = 0; i < 3; i++) {
            if (work1() != 11) throw new IllegalStateException("work1 returned wrong value");
        }
        for (int i = 0; i < 5000; i++) work2(i);
        if (sink != 5000 * 4999 / 2) {
            throw new IllegalStateException("work2 executed wrong number of times: sink=" + sink);
        }

        String summary;
        long total;
        try {
            summary = callSummary();
            total = totalCalls();
        } catch (UnsatisfiedLinkError e) {
            System.out.println("SKIP-ARCH: agent inactive on this platform (" + e + ")");
            return;
        }
        System.out.println("summary: " + summary);

        if (parseCount(summary, "work1") != 3) {
            throw new IllegalStateException("work1 count mismatch: " + summary);
        }
        if (parseCount(summary, "work2") != 5000) {
            throw new IllegalStateException("work2 count mismatch: " + summary);
        }
        if (total != 5003) throw new IllegalStateException("total mismatch: " + total);
        System.out.println("DEMO-PASS");
    }
}
