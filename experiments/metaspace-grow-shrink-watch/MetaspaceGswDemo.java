import java.lang.invoke.MethodHandles;
import java.util.ArrayList;
import java.util.List;

/**
 * Drives Metaspace grow/shrink threshold decisions by churning class metadata.
 *
 * Phase 1 monotonically grows committed Metaspace by defining and RETAINING many
 * hidden classes, pushing usage past the (deliberately small) -XX:MetaspaceSize
 * initial threshold so MetaspaceGC::compute_new_size() raises the high-water
 * mark -> GROW decisions. Phase 2 releases the classes and forces GCs, after
 * which compute_new_size() runs again (steady, or shrink once the JVM's own
 * _shrink_factor damping has ramped up over repeated over-capacity GCs).
 *
 * Run with a low -XX:MetaspaceSize (e.g. 8m) so growth actually triggers.
 * Prints "MetaspaceGswDemo done" on completion; the agent prints its decision
 * summary at VMDeath.
 */
public class MetaspaceGswDemo {

    static byte[] ownBytes() throws Exception {
        String name = MetaspaceGswDemo.class.getName().replace('.', '/') + ".class";
        try (java.io.InputStream in = ClassLoader.getSystemResourceAsStream(name)) {
            return in.readAllBytes();
        }
    }

    public static void main(String[] args) throws Exception {
        MethodHandles.Lookup lookup = MethodHandles.lookup();
        byte[] template = ownBytes();

        // Phase 1: grow. Retain every hidden class so committed Metaspace climbs
        // past the initial threshold and the high-water mark is raised.
        List<Class<?>> keep = new ArrayList<>();
        for (int r = 0; r < 200; r++) {
            for (int i = 0; i < 300; i++) {
                try {
                    keep.add(lookup.defineHiddenClass(template, true,
                            MethodHandles.Lookup.ClassOption.NESTMATE).lookupClass());
                } catch (Throwable ignored) {
                    // Hidden-class definition may be rejected on some builds; keep going.
                }
            }
            if (r % 20 == 0) System.gc(); // trigger compute_new_size as we climb
        }
        int pinned = keep.size();
        System.gc();

        // Phase 2: release and collect, so the threshold is recomputed again.
        keep = null;
        lookup = null;
        for (int i = 0; i < 10; i++) {
            System.gc();
            Thread.sleep(10);
        }

        System.out.println("MetaspaceGswDemo done (pinned classes grown: " + pinned + ")");
    }
}
