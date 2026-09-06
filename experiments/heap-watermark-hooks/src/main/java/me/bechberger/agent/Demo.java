package me.bechberger.agent;

import java.util.ArrayList;

/**
 * Demo for heap-watermark-hooks.
 *
 * Registers hooks at 40%, 55%, and 70% (the last with fullGcFirst=true).
 * Then allocates memory to cross each threshold.
 */
public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("heap-watermark-hooks demo");
        System.out.println("Registers Java Runnable callbacks via HeapWatermark.register().");
        System.out.println();

        HeapWatermark.register(0.40, false, 5, () ->
            System.out.println("  [hook] 40% crossed — consider soft cache eviction"));

        HeapWatermark.register(0.55, false, 5, () ->
            System.out.println("  [hook] 55% crossed — dropping non-essential caches"));

        HeapWatermark.register(0.70, true, 5, () ->
            System.out.println("  [hook] 70% still full after full GC — trigger heap dump!"));

        System.out.println("Registered " + HeapWatermark.hookCount() + " hooks.");
        System.out.println("Allocating to push heap up...");
        System.out.println();

        Runtime rt = Runtime.getRuntime();
        ArrayList<byte[]> hold = new ArrayList<>();
        for (int i = 0; i < 30; i++) {
            hold.add(new byte[1024 * 1024]);
            long used = rt.totalMemory() - rt.freeMemory();
            long max  = rt.maxMemory();
            System.out.printf("  allocated %2dMB  heap %.0f%% used%n",
                i + 1, 100.0 * used / max);
            Thread.sleep(30);
        }

        System.out.println();
        System.out.println("Triggering explicit GC...");
        System.gc();
        Thread.sleep(300);

        System.out.println("Demo done. Check output above for [hook] lines.");
        hold.clear();
    }
}
