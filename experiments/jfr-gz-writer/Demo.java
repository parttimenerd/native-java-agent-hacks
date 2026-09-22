import java.io.BufferedInputStream;
import java.io.FileInputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.GZIPInputStream;

public class Demo {
    // Exit code set by shutdown hook; read by main to propagate.
    private static final AtomicInteger exitCode = new AtomicInteger(-1);

    public static void main(String[] args) throws Exception {
        System.out.println("jfr-gz-writer demo");

        Path jfrPath = Path.of("/tmp/jfr-gz-writer-test.jfr");
        Path gzPath  = Path.of("/tmp/jfr-gz-writer-test.jfr.gz");

        // Shutdown hook: wait for .gz to be produced, then validate.
        // The JFR agent flushes the final chunk during VMDeath/shutdown,
        // so we must validate AFTER the JVM has started tearing down.
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            try {
                long gzPrev = -1;
                for (int i = 0; i < 200; i++) {   // poll up to 10 s
                    Thread.sleep(50);
                    if (!Files.exists(gzPath)) continue;
                    long cur = Files.size(gzPath);
                    if (cur > 0 && cur == gzPrev) break;   // stable → done
                    gzPrev = cur;
                }
                boolean pass = validate(jfrPath, gzPath);
                exitCode.set(pass ? 0 : 1);
                if (!pass) Runtime.getRuntime().halt(1);
            } catch (Exception e) {
                e.printStackTrace();
                exitCode.set(1);
                Runtime.getRuntime().halt(1);
            }
        }, "jfr-gz-demo-validator"));

        // Workload: keep the JVM busy so JFR has events to record.
        long sink = 0;
        long end = System.currentTimeMillis() + 2500;
        while (System.currentTimeMillis() < end) {
            for (int i = 0; i < 100_000; i++) sink += i;
            Thread.sleep(10);
        }
        System.out.println("load done sink=" + sink);
        // Return normally — JVM shutdown fires the hook above.
    }

    private static boolean validate(Path jfrPath, Path gzPath) throws Exception {
        boolean rawExists = Files.exists(jfrPath) && Files.size(jfrPath) > 512;
        boolean gzExists  = Files.exists(gzPath);
        long    gzSize    = gzExists ? Files.size(gzPath) : 0L;

        boolean gzValid  = false;
        boolean jfrMagic = false;
        if (gzExists && gzSize > 0) {
            try (GZIPInputStream gis = new GZIPInputStream(
                     new BufferedInputStream(new FileInputStream(gzPath.toFile())))) {
                byte[] header = gis.readNBytes(4);
                gzValid  = true;
                // JFR magic: "FLR\0" (SapMachine/OpenJDK 25) or "FLR\1" (older)
                jfrMagic = header.length == 4
                        && header[0] == 'F'
                        && header[1] == 'L'
                        && header[2] == 'R'
                        && (header[3] == '\0' || header[3] == '\1');
            } catch (Exception e) {
                System.out.println("gz read error: " + e);
            }
        }

        System.out.println("JFR-GZ-WRITER rawExists="  + rawExists);
        System.out.println("JFR-GZ-WRITER gzExists="   + gzExists);
        System.out.println("JFR-GZ-WRITER gzSize="     + gzSize);
        System.out.println("JFR-GZ-WRITER gzValid="    + gzValid);
        System.out.println("JFR-GZ-WRITER jfrMagic="   + jfrMagic);

        boolean pass = !rawExists && gzExists && gzSize > 0 && gzValid && jfrMagic;
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        return pass;
    }
}
