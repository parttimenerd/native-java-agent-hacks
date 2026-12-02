import java.lang.management.ManagementFactory;

public class HelloPatch {
    public static void main(String[] args) throws Exception {
        // Query the GC beans — this triggers G1CollectedHeap::name() through the vtable
        ManagementFactory.getGarbageCollectorMXBeans().forEach(gc ->
            System.out.println("GC bean name: " + gc.getName()));

        // Trigger GC and check heap name via diagnostic output
        System.gc();
        Thread.sleep(50);
        System.out.println("HELLO-PATCH-DONE");
    }
}
