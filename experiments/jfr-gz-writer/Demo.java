import jdk.jfr.Recording;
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

        Files.deleteIfExists(jfrPath);
        Files.deleteIfExists(gzPath);

        // Start a recording and generate load to produce JFR events.
        Recording rec = new Recording();
        rec.start();

        long sink = 0;
        for (int i = 0; i < 2_000_000; i++) sink += i;
        System.out.println("load done sink=" + sink);

        rec.stop();
        rec.close();

        // Give the agent's compress thread a moment to finish gzclose().
        Thread.sleep(1000);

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
                // JFR magic: "FLR" + 0x00 (SapMachine/OpenJDK 25) or 0x01 (older builds)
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
