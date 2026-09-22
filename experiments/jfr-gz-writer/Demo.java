import java.io.BufferedInputStream;
import java.io.FileInputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.GZIPInputStream;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("jfr-gz-writer demo");

        Path jfrPath = Path.of("/tmp/jfr-gz-writer-test.jfr");
        Path gzPath  = Path.of("/tmp/jfr-gz-writer-test.jfr.gz");

        long sink = 0;
        long end = System.currentTimeMillis() + 2500;
        while (System.currentTimeMillis() < end) {
            for (int i = 0; i < 100_000; i++) sink += i;
            Thread.sleep(10);
        }
        System.out.println("load done sink=" + sink);

        // Poll until the gz appears and stops growing (compressor thread writes it).
        long gzPrev = -1;
        for (int i = 0; i < 100; i++) {
            Thread.sleep(50);
            if (!Files.exists(gzPath)) continue;
            long cur = Files.size(gzPath);
            if (cur > 0 && cur == gzPrev) break;  // stable size → done
            gzPrev = cur;
        }

        validate(jfrPath, gzPath);
    }

    private static void validate(Path jfrPath, Path gzPath) throws Exception {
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
        if (!pass) System.exit(1);
    }
}
