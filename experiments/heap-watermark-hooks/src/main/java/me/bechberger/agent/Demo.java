package me.bechberger.agent;

import java.util.ArrayList;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Verifiable demo for heap-watermark-hooks.
 *
 * Exit markers pytest greps for:
 *   HOOK-40-FIRED    — simple Runnable hook at 40% fired
 *   HOOK-55-FIRED    — Listener hook at 55% fired with heap stats
 *   HOOK-70-FIRED    — fullGcFirst hook at 70% fired
 *   HOOK-DEREGISTER-OK — hook cancelled before firing, confirming cancel() works
 *   DEMO-PASS        — all assertions passed
 */
public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("heap-watermark-hooks demo");
        System.out.println();

        AtomicBoolean fired40  = new AtomicBoolean(false);
        AtomicBoolean fired55  = new AtomicBoolean(false);
        AtomicBoolean fired70  = new AtomicBoolean(false);
        AtomicBoolean firedCancelled = new AtomicBoolean(false);
        AtomicInteger listenerUsedMB = new AtomicInteger(-1);

        // Hook 1: simple Runnable at 40%
        HeapWatermark.HookToken tok40 = HeapWatermark.onHeapAbove(0.40)
            .cooldown(0)
            .run(() -> {
                if (fired40.compareAndSet(false, true))
                    System.out.println("HOOK-40-FIRED");
            });

        // Hook 2: Listener at 55% — receives heap stats
        HeapWatermark.HookToken tok55 = HeapWatermark.onHeapAbove(0.55)
            .cooldown(0)
            .call((pct, usedBytes, capBytes) -> {
                if (fired55.compareAndSet(false, true)) {
                    listenerUsedMB.set((int)(usedBytes >> 20));
                    System.out.printf("HOOK-55-FIRED used=%dMB cap=%dMB pct=%.1f%%%n",
                        usedBytes >> 20, capBytes >> 20, pct);
                }
            });

        // Hook 3: fullGcFirst at 70%
        HeapWatermark.HookToken tok70 = HeapWatermark.onHeapAbove(0.70)
            .doFullGcFirst()
            .cooldown(0)
            .run(() -> {
                if (fired70.compareAndSet(false, true))
                    System.out.println("HOOK-70-FIRED");
            });

        // Hook 4: register at 30%, then immediately cancel — must never fire
        HeapWatermark.HookToken tokCancel = HeapWatermark.onHeapAbove(0.30)
            .cooldown(0)
            .run(() -> firedCancelled.set(true));
        tokCancel.cancel();

        System.out.println("Hooks registered: " + HeapWatermark.hookCount() +
            " active (1 cancelled)");
        System.out.println("Allocating to push heap above 70%...");

        Runtime rt = Runtime.getRuntime();
        ArrayList<byte[]> hold = new ArrayList<>();
        for (int i = 0; i < 90; i++) {
            hold.add(new byte[1024 * 1024]);
            long used = rt.totalMemory() - rt.freeMemory();
            long max  = rt.maxMemory();
            double pct = 100.0 * used / max;
            if (i % 10 == 9 || pct > 60)
                System.out.printf("  %2dMB allocated  heap %.0f%% used%n", i + 1, pct);
            Thread.sleep(10);
            // Stop once all three hooks have fired, or at 85% to stay clear of GC pressure crash
            if ((fired40.get() && fired55.get() && fired70.get()) || pct > 85.0) break;
        }

        System.out.println("Triggering explicit GC...");
        System.gc();
        Thread.sleep(400);

        // Assertions
        System.out.println();
        boolean pass = true;

        if (fired40.get()) {
            System.out.println("  OK: 40% hook fired");
        } else {
            System.out.println("  FAIL: 40% hook did not fire");
            pass = false;
        }

        if (fired55.get()) {
            System.out.println("  OK: 55% listener fired, usedMB=" + listenerUsedMB.get());
        } else {
            System.out.println("  FAIL: 55% listener did not fire");
            pass = false;
        }

        if (fired70.get()) {
            System.out.println("  OK: 70% fullGcFirst hook fired");
        } else {
            System.out.println("  FAIL: 70% hook did not fire");
            pass = false;
        }

        if (!firedCancelled.get()) {
            System.out.println("  OK: cancelled hook never fired");
            System.out.println("HOOK-DEREGISTER-OK");
        } else {
            System.out.println("  FAIL: cancelled hook was invoked");
            pass = false;
        }

        if (pass) {
            System.out.println("DEMO-PASS");
        } else {
            System.out.println("DEMO-FAIL");
            System.exit(1);
        }
        hold.clear();
    }
}
