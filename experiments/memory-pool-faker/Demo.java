import java.lang.management.*;
import java.util.List;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("memory-pool-faker demo");
        System.out.println("Patches G1EdenPool::get_memory_usage (vtable slot resolved at load time)");
        System.out.println("JMX memory pool stats for G1 Eden will be deflated 100x.");
        System.out.println();

        // Force some allocations to fill Eden
        byte[][] sinks = new byte[500][];
        for (int i = 0; i < 500; i++) {
            sinks[i] = new byte[8192];
        }

        // Now query JMX memory pools
        List<MemoryPoolMXBean> pools = ManagementFactory.getMemoryPoolMXBeans();
        System.out.printf("%-30s  %10s  %10s  %10s%n", "Pool", "Init(KB)", "Used(KB)", "Committed(KB)");
        System.out.println("-".repeat(70));
        for (MemoryPoolMXBean pool : pools) {
            MemoryUsage u = pool.getUsage();
            if (u == null) continue;
            System.out.printf("%-30s  %10d  %10d  %10d%n",
                pool.getName(),
                u.getInit() / 1024,
                u.getUsed() / 1024,
                u.getCommitted() / 1024);
        }

        System.out.println();
        System.out.println("Check stderr for [memory-pool-faker] logs showing real vs. faked values.");
        System.out.println("G1 Eden Space used/committed should appear ~100x smaller than actual.");
        System.out.println("Demo done.");

        // Keep sinks alive so Eden is actually used
        long sum = 0;
        for (byte[] s : sinks) sum += s.length;
        System.out.println("(Allocated " + sum / 1024 + " KB of objects during demo)");
    }
}
