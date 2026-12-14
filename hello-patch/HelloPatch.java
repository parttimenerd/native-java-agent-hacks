import java.lang.management.ManagementFactory;

/**
 * Workload for the hello-patch agent.  The agent patches the heap object's
 * vtable at VMInit (before main runs); this program then exercises the JVM so
 * that many *other* virtual calls go through the heap's private vtable copy —
 * a crash here would mean the copy is incomplete.
 */
public class HelloPatch {
    public static void main(String[] args) throws Exception {
        // Memory-manager queries walk the heap's memory managers/pools.
        ManagementFactory.getGarbageCollectorMXBeans().forEach(gc ->
            System.out.println("GC bean name: " + gc.getName()));

        // A full GC dispatches many CollectedHeap virtuals on the patched object.
        System.gc();
        Thread.sleep(50);
        System.out.println("HELLO-PATCH-DONE");
    }
}
