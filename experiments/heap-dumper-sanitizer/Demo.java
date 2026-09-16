import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HexFormat;

public class Demo {
    static native long probeCalls();
    static native long primitiveFieldCalls();
    static native long objectFieldCalls();
    static native int lastTag();
    static native long zeroedCalls();
    static native long primArrayCalls();
    static native long objectArrayCalls();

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
        System.out.println("heap-dumper-sanitizer lower seam probe demo");

        SecretBox box = new SecretBox();
        box.owner = box.owner + "-" + box.pin;

        Path requested = Path.of("/tmp/heap-dumper-sanitizer-requested-"
                + ProcessHandle.current().pid() + "-" + System.nanoTime() + ".hprof");
        Files.deleteIfExists(requested);

        String reply = runJcmd("GC.heap_dump", requested.toString());
        Thread.sleep(1000L);

        long calls = probeCalls();
        long primitiveCalls = primitiveFieldCalls();
        long objectCalls = objectFieldCalls();
        long zeroed = zeroedCalls();
        long primArrayCalls = primArrayCalls();
        long objectArrayCalls = objectArrayCalls();
        int last = lastTag();
        boolean exists = Files.exists(requested);
        long size = exists ? Files.size(requested) : -1L;
        boolean replyLooksReal = reply.contains("Heap dump file created");
        byte[] dumpBytes = exists ? Files.readAllBytes(requested) : new byte[0];

        byte[] tokenBytes = HexFormat.of().parseHex("8877665544332211");
        byte[] pinBytes = HexFormat.of().parseHex("00067932");
        byte[] codeBytes = HexFormat.of().parseHex("7B7C");
        byte[] markerBytes = HexFormat.of().parseHex("7D7E");
        byte[] ownerAscii = "alice-424242".getBytes(StandardCharsets.UTF_8);
        byte[] arraySecret = HexFormat.of().parseHex("0102030405060708");
        byte[] aliasAscii = "bob-secret".getBytes(StandardCharsets.UTF_8);

        boolean tokenPresent = contains(dumpBytes, tokenBytes);
        boolean pinPresent = contains(dumpBytes, pinBytes);
        boolean codePresent = contains(dumpBytes, codeBytes);
        boolean markerPresent = contains(dumpBytes, markerBytes);
        boolean ownerPresent = contains(dumpBytes, ownerAscii);
        boolean arraySecretPresent = contains(dumpBytes, arraySecret);
        boolean aliasPresent = contains(dumpBytes, aliasAscii);

        System.out.println("jcmd reply:\n" + reply);
        System.out.println("HEAP-DUMPER-SANITIZER calls=" + calls
                + " primitiveCalls=" + primitiveCalls
                + " objectCalls=" + objectCalls
                + " zeroedCalls=" + zeroed
                + " primArrayCalls=" + primArrayCalls
                + " objectArrayCalls=" + objectArrayCalls
                + " lastTag=" + last
                + " requestedExists=" + exists
                + " requestedSize=" + size
                + " replyLooksReal=" + replyLooksReal
                + " tokenPresent=" + tokenPresent
                + " pinPresent=" + pinPresent
                + " codePresent=" + codePresent
                + " markerPresent=" + markerPresent
                + " ownerPresent=" + ownerPresent
                + " arraySecretPresent=" + arraySecretPresent
                + " aliasPresent=" + aliasPresent);

        boolean pass = exists && size > 32L && replyLooksReal
                && calls > 0 && primitiveCalls > 0 && objectCalls > 0 && zeroed > 0 && last != 0
                && primArrayCalls > 0 && objectArrayCalls > 0
                && !tokenPresent && !pinPresent && !codePresent && !markerPresent
                && arraySecretPresent
                && aliasPresent && ownerPresent;
        System.out.println();
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}