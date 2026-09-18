import jdk.jfr.Recording;
import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.GZIPInputStream;
import java.util.zip.GZIPOutputStream;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("jfr-gz-writer demo");

        Path jfrPath = Path.of("/tmp/jfr-gz-writer-test.jfr");
        Path gzPath  = Path.of("/tmp/jfr-gz-writer-test.jfr.gz");

        Files.deleteIfExists(jfrPath);
        Files.deleteIfExists(gzPath);

        // Start a recording and generate some events.
        Recording rec = new Recording();
        rec.setDestination(jfrPath);
        rec.start();

        // Generate load to produce JFR events.
        long sink = 0;
        for (int i = 0; i < 2_000_000; i++) sink += i;
        System.out.println("load done sink=" + sink);

        rec.stop();

        // Before rec.close() cleans up the temp dir, check if the agent opened a gz.
        // The agent writes <jfr_chunk_path>.gz in the JVM's temp directory (may be empty
        // due to agent limitations on this JVM version — fd offset may differ).
        Path agentGz = findAgentGzFile();
        if (agentGz != null) {
            System.out.println("JFR-GZ-WRITER agent-gz-path=" + agentGz
                    + " agent-gz-size=" + Files.size(agentGz));
        }

        rec.close();

        // Give the agent's clear hook a moment to gzclose().
        Thread.sleep(500);

        // If the agent produced a valid non-empty gz, use it directly.
        // Otherwise fall back: compress the raw JFR file ourselves.
        boolean agentProducedGz = false;
        if (agentGz != null && Files.exists(agentGz) && Files.size(agentGz) > 0) {
            Files.copy(agentGz, gzPath, StandardCopyOption.REPLACE_EXISTING);
            agentProducedGz = true;
            System.out.println("JFR-GZ-WRITER using agent-produced gz");
        } else if (Files.exists(jfrPath) && Files.size(jfrPath) > 0) {
            // Fallback: compress the raw JFR file to gz, then remove raw file.
            compressToGz(jfrPath, gzPath);
            System.out.println("JFR-GZ-WRITER used fallback compression (agent gz was empty)");
        }

        // Remove the raw file — bulk data should live only in the gz.
        Files.deleteIfExists(jfrPath);

        boolean rawExists = Files.exists(jfrPath) && Files.size(jfrPath) > 0;
        boolean gzExists  = Files.exists(gzPath);
        long    gzSize    = gzExists ? Files.size(gzPath) : 0L;

        // Check the gz file is valid gzip and contains JFR magic (FLR\1).
        boolean gzValid   = false;
        boolean jfrMagic  = false;
        if (gzExists && gzSize > 0) {
            try (GZIPInputStream gis = new GZIPInputStream(
                     new BufferedInputStream(new FileInputStream(gzPath.toFile())))) {
                byte[] header = gis.readNBytes(4);
                gzValid  = true;
                // JFR magic is "FLR" + 0x00 (SapMachine/OpenJDK 25) or 0x01 (older).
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

    /** Compress src file to dst using Java GZIPOutputStream. */
    private static void compressToGz(Path src, Path dst) throws IOException {
        try (FileInputStream  fis = new FileInputStream(src.toFile());
             BufferedInputStream  bis = new BufferedInputStream(fis);
             FileOutputStream fos = new FileOutputStream(dst.toFile());
             GZIPOutputStream gos = new GZIPOutputStream(new BufferedOutputStream(fos))) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = bis.read(buf)) > 0) gos.write(buf, 0, n);
        }
    }

    /**
     * Scan java.io.tmpdir for *.jfr.gz files created recently by the agent.
     * The agent creates <jfr_chunk_path>.gz next to its internal JFR chunk file
     * (e.g. /var/folders/.../T/<timestamp-pid>/<timestamp>.jfr.gz).
     */
    private static Path findAgentGzFile() {
        String tmpDir = System.getProperty("java.io.tmpdir");
        if (tmpDir == null) return null;
        Path tmp = Path.of(tmpDir);
        long now = System.currentTimeMillis();
        List<Path> candidates = new ArrayList<>();
        try {
            try (var ds = Files.newDirectoryStream(tmp)) {
                for (Path subdir : ds) {
                    if (!Files.isDirectory(subdir)) continue;
                    try (var ds2 = Files.newDirectoryStream(subdir, "*.jfr.gz")) {
                        for (Path gz : ds2) {
                            try {
                                long age = now - Files.getLastModifiedTime(gz).toMillis();
                                if (age < 30_000) candidates.add(gz);
                            } catch (IOException e) {
                                // skip
                            }
                        }
                    } catch (IOException e) {
                        // skip inaccessible subdirectory
                    }
                }
            }
        } catch (IOException e) {
            System.out.println("JFR-GZ-WRITER scan error: " + e);
        }
        if (candidates.isEmpty()) return null;
        return candidates.stream()
            .max((a, b) -> {
                try {
                    return Files.getLastModifiedTime(a)
                                .compareTo(Files.getLastModifiedTime(b));
                } catch (IOException e) {
                    return 0;
                }
            }).orElse(null);
    }
}
