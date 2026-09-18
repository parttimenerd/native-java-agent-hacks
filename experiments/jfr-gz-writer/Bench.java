import jdk.jfr.Recording;
import java.nio.file.Files;
import java.nio.file.Path;

/**
 * Runs a JFR recording around a Renaissance benchmark invocation and prints
 * the resulting file sizes.  Used by the Makefile bench target.
 *
 * Usage:
 *   # with agent (gz output):
 *   java -agentpath:... Bench gz <renaissance.jar> <benchmark> <reps> <jfr_path> <gz_path>
 *   # plain JFR (no agent):
 *   java Bench plain <renaissance.jar> <benchmark> <reps> <jfr_path>
 */
public class Bench {
    public static void main(String[] args) throws Exception {
        if (args.length < 5) {
            System.err.println("usage: Bench gz|plain <jar> <benchmark> <reps> <jfr_path> [gz_path]");
            System.exit(1);
        }
        String mode      = args[0];
        String jar       = args[1];
        String benchmark = args[2];
        int    reps      = Integer.parseInt(args[3]);
        Path   jfrPath   = Path.of(args[4]);
        Path   gzPath    = args.length > 5 ? Path.of(args[5]) : null;

        Files.deleteIfExists(jfrPath);
        if (gzPath != null) Files.deleteIfExists(gzPath);

        Recording rec = new Recording();
        if ("plain".equals(mode)) {
            rec.setDestination(jfrPath);
        }
        rec.start();

        // Load and run the Renaissance benchmark via reflection so we don't
        // need it on the compile-time classpath.
        ClassLoader cl = new java.net.URLClassLoader(
            new java.net.URL[]{ Path.of(jar).toUri().toURL() },
            ClassLoader.getSystemClassLoader());
        Class<?> launcher = cl.loadClass("org.renaissance.core.Launcher");
        // Renaissance's main() accepts String[] args
        launcher.getMethod("main", String[].class)
                .invoke(null, (Object) new String[]{ "--repetitions", String.valueOf(reps), benchmark });

        rec.stop();
        rec.close();

        if ("gz".equals(mode)) {
            // Give the agent's compressor thread a moment to finish.
            Thread.sleep(2000);
        }

        long jfrSize = Files.exists(jfrPath) ? Files.size(jfrPath) : 0L;
        long gzSize  = (gzPath != null && Files.exists(gzPath)) ? Files.size(gzPath) : 0L;

        System.out.println("BENCH mode=" + mode + " benchmark=" + benchmark
                + " reps=" + reps
                + " jfr_bytes=" + jfrSize
                + " gz_bytes=" + gzSize);
    }
}
