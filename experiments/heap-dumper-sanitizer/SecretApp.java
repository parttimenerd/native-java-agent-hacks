import java.lang.management.ManagementFactory;
import java.util.ArrayList;
import java.util.List;

import com.sun.management.HotSpotDiagnosticMXBean;

/**
 * Small "application with secrets" for the README walkthrough and the
 * end-to-end tests: it keeps a password String, a char[] PIN, a byte[] key,
 * a long[] of account numbers and an object with scalar fields reachable from
 * static fields, prints them, and then waits to be dumped.
 *
 * The secret values are assembled at run time so they never exist as a
 * constant-pool Symbol (which would land in the dump's UTF8 records and
 * defeat a "this string must be gone" check).
 *
 * Modes:
 *   SecretApp wait            print SECRETS + READY, block until stdin closes
 *                             (take the dump with jcmd/jmap meanwhile)
 *   SecretApp mxbean <path>   dump via HotSpotDiagnosticMXBean.dumpHeap, exit
 *   SecretApp oom             allocate until OutOfMemoryError (combine with
 *                             -XX:+HeapDumpOnOutOfMemoryError)
 *   SecretApp fill <MB> wait  like wait, but also keep <MB> MiB of non-zero
 *                             byte[] data alive (gives parallel dumps real
 *                             work for several dump workers)
 */
public class SecretApp {

    /** Scalar fields are NOT redacted by the agent (only primitive arrays). */
    static final class Account {
        long token = 0x1122334455667788L;
        int pin = 424242;
        double balance = 1234.5d;
        String owner;
        char[] pinChars;
        byte[] key;
        long[] accountNumbers;
    }

    static Account ACCOUNT;
    static String PASSWORD;
    static List<byte[]> FILL = new ArrayList<>();

    static void initSecrets() {
        Account a = new Account();
        PASSWORD = "S3CR3T-" + Long.toString(0x5EC2E7L * 977, 36).toUpperCase() + "-PASSWORD";
        a.owner = "owner-" + Integer.toString(31337 * 7, 16) + "-alice";
        // not a compile-time constant (javac would fold "PIN" + 9234 into a literal)
        a.pinChars = ("PIN" + Integer.toString(8000 + Integer.parseInt("1234"))).toCharArray();
        a.key = new byte[32];
        for (int i = 0; i < a.key.length; i++) a.key[i] = (byte) (0xA5 ^ (i * 29));
        a.accountNumbers = new long[] {0x0DEC0DED5EC2E701L, 0x0DEC0DED5EC2E702L};
        ACCOUNT = a;
        StringBuilder key = new StringBuilder();
        for (byte b : a.key) key.append(String.format("%02x", b));
        System.out.println("SECRETS password=" + PASSWORD + " owner=" + a.owner
                + " pin=" + new String(a.pinChars) + " key=" + key
                + " account=" + Long.toHexString(a.accountNumbers[0]));
    }

    public static void main(String[] args) throws Exception {
        initSecrets();
        String mode = args.length > 0 ? args[0] : "wait";
        switch (mode) {
            case "wait" -> waitForStdinClose();
            case "fill" -> {
                int mb = Integer.parseInt(args[1]);
                for (int i = 0; i < mb; i++) {
                    byte[] chunk = new byte[1 << 20];
                    java.util.Arrays.fill(chunk, (byte) (i | 1));
                    FILL.add(chunk);
                }
                waitForStdinClose();
            }
            case "mxbean" -> {
                try {
                    ManagementFactory.getPlatformMXBean(HotSpotDiagnosticMXBean.class)
                            .dumpHeap(args[1], true);
                    System.out.println("MXBEAN-DUMPED " + args[1]);
                } catch (Exception e) {
                    System.out.println("MXBEAN-REFUSED " + e);
                }
            }
            case "oom" -> {
                List<long[]> hog = new ArrayList<>();
                try {
                    while (true) hog.add(new long[256 * 1024]);
                } catch (OutOfMemoryError e) {
                    hog.clear();
                    System.out.println("OOM-DONE");
                }
            }
            default -> throw new IllegalArgumentException("unknown mode " + mode);
        }
        // keep everything reachable until the very end
        System.out.println("BYE " + (ACCOUNT.pin + PASSWORD.length() + FILL.size()));
    }

    static void waitForStdinClose() throws Exception {
        System.out.println("READY " + ProcessHandle.current().pid());
        System.out.flush();
        while (System.in.read() >= 0) { /* until EOF */ }
    }
}
