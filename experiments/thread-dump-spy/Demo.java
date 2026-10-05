import java.lang.management.*;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("thread-dump-spy demo");
        System.out.println("Patches doit() on VM_ThreadDump, VM_PrintThreads, VM_FindDeadlocks");
        System.out.println("Every thread dump — jstack, jcmd Thread.print, ThreadMXBean — is logged.");
        System.out.println();

        ThreadMXBean tmx = ManagementFactory.getThreadMXBean();

        // Trigger three thread dumps via different APIs
        System.out.println("--- Dump 1: ThreadMXBean.dumpAllThreads ---");
        ThreadInfo[] infos = tmx.dumpAllThreads(true, true);
        System.out.println("  Got " + infos.length + " thread info(s)");
        System.out.println();

        System.out.println("--- Dump 2: ThreadMXBean.getThreadInfo (all IDs) ---");
        long[] ids = tmx.getAllThreadIds();
        ThreadInfo[] infos2 = tmx.getThreadInfo(ids, Integer.MAX_VALUE);
        System.out.println("  Got " + infos2.length + " thread info(s)");
        System.out.println();

        System.out.println("--- Dump 3: jcmd Thread.print ---");
        String pid = java.lang.management.ManagementFactory.getRuntimeMXBean().getName().split("@")[0];
        ProcessBuilder pb = new ProcessBuilder("jcmd", pid, "Thread.print");
        pb.redirectErrorStream(true);
        Process p = pb.start();
        String out = new String(p.getInputStream().readAllBytes());
        p.waitFor();
        // Just print summary line
        long lineCount = out.lines().count();
        System.out.println("  jcmd output: " + lineCount + " lines");
        System.out.println();

        System.out.println("Check stderr for [thread-dump-spy] logs: VM_ThreadDump hits from the");
        System.out.println("ThreadMXBean dumps, VM_PrintThreads + VM_FindDeadlocks hits from jcmd.");
        System.out.println("(ThreadMXBean.getThreadInfo with stack depth < max may not go through VM_ThreadDump)");
        System.out.println("Demo done.");
    }
}
