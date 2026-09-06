package me.bechberger.agent;

import java.util.ArrayList;
import java.util.List;

/**
 * Java API for the heap-watermark-hooks agent.
 *
 * <p>Register Runnable callbacks that fire when heap usage crosses a configured
 * watermark after a GC.  Each hook independently specifies its threshold and
 * whether a full GC should run first before the callback is invoked.
 *
 * <p>Usage:
 * <pre>{@code
 *   HeapWatermark.register(0.8, false, () -> myCache.clear());
 *   HeapWatermark.register(0.9, true,  () -> emergencyDump());
 * }</pre>
 *
 * <p>Requires {@code -agentpath:libheap_watermark_hooks.dylib} at JVM startup.
 * The agent auto-appends the API jar to the boot class path so this class is
 * always visible regardless of application class loader.
 *
 * <p>Thread safety: {@link #register} may be called from any thread at any time.
 * Hooks are invoked on a JVM-internal thread; keep them short and non-blocking.
 */
public final class HeapWatermark {

    /** Registered hooks, protected by the class monitor. */
    private static final List<HookEntry> hooks = new ArrayList<>();

    private HeapWatermark() {}

    /**
     * Register a hook that fires when heap usage exceeds {@code watermarkFraction}.
     *
     * @param watermarkFraction  threshold as a fraction in (0, 1], e.g. {@code 0.8} for 80 %
     * @param fullGcFirst        if {@code true}, a full GC is triggered before evaluating
     *                           the threshold; only fires if heap is still above it afterwards
     * @param hook               callback to invoke; runs on a VM internal thread — keep it short
     */
    public static synchronized void register(double watermarkFraction,
                                              boolean fullGcFirst,
                                              Runnable hook) {
        register(watermarkFraction, fullGcFirst, 60, hook);
    }

    /**
     * Register a hook with an explicit cooldown.
     *
     * @param watermarkFraction  threshold as a fraction in (0, 1]
     * @param fullGcFirst        trigger full GC and re-check before firing
     * @param cooldownSeconds    minimum seconds between consecutive firings of this hook
     * @param hook               callback
     */
    public static synchronized void register(double watermarkFraction,
                                              boolean fullGcFirst,
                                              int cooldownSeconds,
                                              Runnable hook) {
        if (watermarkFraction <= 0.0 || watermarkFraction > 1.0)
            throw new IllegalArgumentException("watermarkFraction must be in (0, 1]: " + watermarkFraction);
        if (hook == null) throw new NullPointerException("hook");
        hooks.add(new HookEntry(watermarkFraction * 100.0, fullGcFirst, cooldownSeconds, hook));
    }

    /**
     * Called by the native agent after every GC.
     *
     * @param heapPct  current heap usage in percent (e.g. 83.2)
     * @return         array of hook IDs (indices into hooks list) whose thresholds were exceeded
     *                 and whose cooldown has elapsed
     */
    static synchronized int[] checkWatermarks(double heapPct) {
        long nowSec = System.currentTimeMillis() / 1000;
        int[] result = new int[hooks.size()];
        int n = 0;
        for (int i = 0; i < hooks.size(); i++) {
            HookEntry e = hooks.get(i);
            if (heapPct >= e.thresholdPct && (nowSec - e.lastFireSec) >= e.cooldownSeconds)
                result[n++] = i;
        }
        return n == result.length ? result : java.util.Arrays.copyOf(result, n);
    }

    /**
     * Called by the native agent to fire a specific hook by index.
     * Returns true if the hook wants a full GC before firing (fullGcFirst flag).
     */
    static boolean wantsFullGc(int index) {
        synchronized (HeapWatermark.class) {
            return index < hooks.size() && hooks.get(index).fullGcFirst;
        }
    }

    /**
     * Called by the native agent to invoke a specific hook by index.
     */
    static void fire(int index) {
        Runnable r;
        synchronized (HeapWatermark.class) {
            if (index >= hooks.size()) return;
            HookEntry e = hooks.get(index);
            e.lastFireSec = System.currentTimeMillis() / 1000;
            r = e.hook;
        }
        r.run();
    }

    /** Returns the number of currently registered hooks. */
    public static synchronized int hookCount() {
        return hooks.size();
    }

    private static final class HookEntry {
        final double   thresholdPct;
        final boolean  fullGcFirst;
        final int      cooldownSeconds;
        final Runnable hook;
        long           lastFireSec = 0;

        HookEntry(double thresholdPct, boolean fullGcFirst, int cooldownSeconds, Runnable hook) {
            this.thresholdPct   = thresholdPct;
            this.fullGcFirst    = fullGcFirst;
            this.cooldownSeconds = cooldownSeconds;
            this.hook           = hook;
        }
    }
}
