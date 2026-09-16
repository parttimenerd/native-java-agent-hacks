import java.nio.file.Files;
import java.nio.file.Path;

public class Demo {
    private static native long blockedStarts();

    private static String runJcmdExpectSuccess(String... args) throws Exception {
        String[] cmd = new String[args.length + 2];
        cmd[0] = System.getProperty("java.home") + "/bin/jcmd";
        cmd[1] = Long.toString(ProcessHandle.current().pid());
        System.arraycopy(args, 0, cmd, 2, args.length);
        Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
        String out = new String(p.getInputStream().readAllBytes());
        int code = p.waitFor();
        if (code != 0) throw new IllegalStateException("jcmd failed: " + out);
        return out;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("jfr-start-policy-guard demo");

        Path blockedPath = Path.of("/tmp/jfr-start-policy-guard-blocked.jfr");
        Files.deleteIfExists(blockedPath);

        String startReply1 = runJcmdExpectSuccess("JFR.start", "name=blockedByPolicyOne", "duration=5s", "filename=" + blockedPath);
        String startReply2 = runJcmdExpectSuccess("JFR.start", "name=blockedByPolicyTwo", "duration=5s", "filename=" + blockedPath);
        long starts = blockedStarts();
        boolean blockedFileExists = Files.exists(blockedPath);

        boolean pass = startReply1.contains("Command executed successfully")
                && startReply2.contains("Command executed successfully")
                && starts == 2
                && !blockedFileExists;

        System.out.println("JFR.start reply #1:\n" + startReply1);
        System.out.println("JFR.start reply #2:\n" + startReply2);
        System.out.println("JFR-START-POLICY-GUARD blockedStarts=" + starts);
        System.out.println("blockedFileExists=" + blockedFileExists);
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}