import java.util.ArrayList;
import java.util.List;

/**
 * structured-jvm-log-bridge demo: generate a few tty/defaultStream writes and
 * prove the agent bridged them to Java as structured records.
 */
public class Demo {

    private static final Object LOCK = new Object();
    private static final List<String> RECORDS = new ArrayList<>();

    static native long seenCount();
    static native long droppedCount();
    static native long emittedCount();
    static native long structuredCount();
    static native long unstructuredCount();

    public static void recordLog(String level, String area, String message) {
        synchronized (LOCK) {
            RECORDS.add((level == null ? "" : level) + "|"
                      + (area == null ? "" : area) + "|"
                      + (message == null ? "" : message));
        }
    }

    private static List<String> snapshot() {
        synchronized (LOCK) {
            return new ArrayList<>(RECORDS);
        }
    }

    public static void main(String[] args) throws Exception {
        System.out.println("structured-jvm-log-bridge demo");

        for (int i = 0; i < 5000; i++) {
            String s = Integer.toString(i);
            if (s.hashCode() == 42) {
                System.out.println("unreachable");
            }
        }

        System.gc();
        Thread.sleep(1500);

        List<String> records = snapshot();
        long seen = seenCount();
        long emitted = emittedCount();
        long dropped = droppedCount();
        long structured = structuredCount();
        long unstructured = unstructuredCount();

        boolean hasAny = !records.isEmpty();
        boolean pass = hasAny && seen >= emitted && emitted > 0 && dropped == 0;

        System.out.println("STRUCTURED-JVM-LOG-BRIDGE seen=" + seen
                + " emitted=" + emitted
                + " dropped=" + dropped
                + " structured=" + structured
                + " unstructured=" + unstructured
                + " records=" + records.size()
                + " hasGcLike=" + records.stream().anyMatch(r -> r.contains("|gc|") || r.contains("GC(")));
        if (!records.isEmpty()) {
            System.out.println("first-record=" + records.get(0));
        }
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}