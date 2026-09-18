import java.nio.file.*;
import java.net.*;

/**
 * Runs Renaissance 'all' benchmarks for JFR training data collection.
 * JFR is controlled entirely via -XX:StartFlightRecording on the command line.
 * Tolerates partial failures (e.g. Spark benchmarks on JDK 25).
 *
 * Usage: java -XX:StartFlightRecording=settings=<jfc>,filename=<out>,dumponexit=true \
 *             CollectJfr <renaissance_jar>
 */
public class CollectJfr {
    public static void main(String[] args) throws Exception {
        if (args.length < 1) {
            System.err.println("usage: CollectJfr <renaissance_jar>");
            System.exit(1);
        }
        ClassLoader cl = new URLClassLoader(
                new URL[]{ Path.of(args[0]).toUri().toURL() },
                ClassLoader.getSystemClassLoader());
        Class<?> launcher = cl.loadClass("org.renaissance.core.Launcher");
        try {
            launcher.getMethod("main", String[].class).invoke(null, (Object) new String[]{"all"});
        } catch (Exception ex) {
            // Renaissance exits non-zero when some benchmarks fail (e.g. Spark on JDK 25).
            // The JFR dump still happens via dumponexit=true.
            System.err.println("CollectJfr: launcher exited with error (partial failure tolerated): " + ex.getCause());
        }
    }
}
