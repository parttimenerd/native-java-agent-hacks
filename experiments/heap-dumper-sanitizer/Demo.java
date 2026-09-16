import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HexFormat;
import java.util.zip.GZIPInputStream;

public class Demo {
    static native long zeroedArrays();
    static native long zeroedBytes();

    static final class SecretBox {
        long token = 0x1122334455667788L;
        int pin = 424242;
        boolean enabled = true;
        short code = (short) 0x7B7C;
        char marker = (char) 0x7D7E;
        double balance = 123.456d;
        String owner = "alice";
        byte[] payload = new byte[] {1, 2, 3, 4};
        long[] ids = new long[] {0x0102030405060708L, 0x1122334455667788L};
        String[] aliases = new String[] {"alice-424242", "bob-secret"};
    }

    private static boolean contains(byte[] haystack, byte[] needle) {
        outer:
        for (int i = 0; i <= haystack.length - needle.length; i++) {
            for (int j = 0; j < needle.length; j++) {
                if (haystack[i + j] != needle[j]) continue outer;
            }
            return true;
        }
        return false;
    }

    private static String runJcmd(String... args) throws Exception {
        String[] cmd = new String[args.length + 2];
        cmd[0] = System.getProperty("java.home") + "/bin/jcmd";
        cmd[1] = Long.toString(ProcessHandle.current().pid());
        System.arraycopy(args, 0, cmd, 2, args.length);
        Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
        String out = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        int code = p.waitFor();
        if (code != 0) throw new IllegalStateException("jcmd failed: " + out);
        return out;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("heap-dumper-sanitizer HPROF stream sanitizer demo");

        SecretBox box = new SecretBox();
        box.owner = box.owner + "-" + box.pin;

        Path requested = Path.of("/tmp/heap-dumper-sanitizer-requested-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Files.deleteIfExists(requested);

        String reply = runJcmd("GC.heap_dump", requested.toString());
        Thread.sleep(1000L);

        long arrays = zeroedArrays();
        long bytes  = zeroedBytes();
        boolean exists = Files.exists(requested);
        long size = exists ? Files.size(requested) : -1L;
        boolean replyLooksReal = reply.contains("Heap dump file created");
        byte[] dumpBytes = exists ? Files.readAllBytes(requested) : new byte[0];

        // primitive field bytes — NOT zeroed (only arrays are sanitized)
        byte[] tokenBytes  = HexFormat.of().parseHex("8877665544332211"); // long token BE
        byte[] pinBytes    = HexFormat.of().parseHex("00067932");          // int 424242 BE
        // primitive array element sequences — MUST be zeroed
        byte[] arraySecret = HexFormat.of().parseHex("0102030405060708"); // ids[0] first 8 bytes
        // reference/string data — untouched
        byte[] ownerAscii  = "alice-424242".getBytes(StandardCharsets.UTF_8);
        byte[] aliasAscii  = "bob-secret".getBytes(StandardCharsets.UTF_8);

        boolean tokenPresent      = contains(dumpBytes, tokenBytes);
        boolean pinPresent        = contains(dumpBytes, pinBytes);
        boolean arraySecretPresent = contains(dumpBytes, arraySecret);
        boolean ownerPresent      = contains(dumpBytes, ownerAscii);
        boolean aliasPresent      = contains(dumpBytes, aliasAscii);
        // 0xDE redact marker: [tag=0xDE][ts=0 4B][len=14 4B]["HPROF-REDACT"][0x01][0x00]
        byte[] markerBytes = HexFormat.of().parseHex("DE000000000000000E4850524f462d524544414354" + "0100");
        boolean markerPresent     = contains(dumpBytes, markerBytes);

        System.out.println("jcmd reply:\n" + reply);
        System.out.println("HEAP-DUMPER-SANITIZER zeroedArrays=" + arrays
                + " zeroedBytes=" + bytes
                + " requestedExists=" + exists
                + " requestedSize=" + size
                + " replyLooksReal=" + replyLooksReal
                + " tokenPresent=" + tokenPresent
                + " pinPresent=" + pinPresent
                + " arraySecretPresent=" + arraySecretPresent
                + " ownerPresent=" + ownerPresent
                + " aliasPresent=" + aliasPresent
                + " markerPresent=" + markerPresent);

        // Arrays are sanitized (zeroed in HPROF stream), fields and strings are not.
        boolean pass = exists && size > 32L && replyLooksReal
                && arrays > 0 && bytes > 0
                && !arraySecretPresent
                && ownerPresent && aliasPresent
                && markerPresent;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);

        // ── GZ dump test ──────────────────────────────────────────────────────
        // Trigger a gz-compressed dump, decompress it, verify array secret is gone.
        Path gzPath = Path.of("/tmp/heap-dumper-sanitizer-gz-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof.gz");
        Files.deleteIfExists(gzPath);

        String gzReply = runJcmd("GC.heap_dump", "-gz=1", gzPath.toString());
        Thread.sleep(1000L);

        boolean gzExists = Files.exists(gzPath);
        boolean gzReplyLooksReal = gzReply.contains("Heap dump file created");

        byte[] gzDumpBytes = new byte[0];
        if (gzExists) {
            try (InputStream fis = Files.newInputStream(gzPath);
                 GZIPInputStream gz = new GZIPInputStream(fis)) {
                gzDumpBytes = gz.readAllBytes();
            }
        }

        long gzArrays = zeroedArrays();
        long gzBytes  = zeroedBytes();
        boolean gzArraySecretPresent = contains(gzDumpBytes, arraySecret);
        boolean gzOwnerPresent       = contains(gzDumpBytes, ownerAscii);
        boolean gzAliasPresent       = contains(gzDumpBytes, aliasAscii);

        System.out.println("GZ-HEAP-DUMPER-SANITIZER zeroedArrays=" + gzArrays
                + " zeroedBytes=" + gzBytes
                + " gzExists=" + gzExists
                + " decompressedSize=" + gzDumpBytes.length
                + " replyLooksReal=" + gzReplyLooksReal
                + " gzArraySecretPresent=" + gzArraySecretPresent
                + " gzOwnerPresent=" + gzOwnerPresent
                + " gzAliasPresent=" + gzAliasPresent);

        boolean gzPass = gzExists && gzDumpBytes.length > 32 && gzReplyLooksReal
                && gzArrays > 0 && gzBytes > 0
                && !gzArraySecretPresent
                && gzOwnerPresent && gzAliasPresent;
        System.out.println(gzPass ? "GZ-DEMO-PASS" : "GZ-DEMO-FAIL");
        if (!gzPass) System.exit(1);
    }
}
