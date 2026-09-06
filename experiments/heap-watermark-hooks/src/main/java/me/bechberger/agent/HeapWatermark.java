package me.bechberger.agent;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Java API for the heap-watermark-hooks native JVMTI agent.
 *
 * <p>Register callbacks that fire when heap usage crosses a configurable
 * watermark after a GC.  Each hook independently controls:
 * <ul>
 *   <li>threshold — fraction of max heap that triggers it (e.g. {@code 0.8} = 80 %)
 *   <li>fullGcFirst — optionally run a full GC and re-check before calling back
 *   <li>cooldown — minimum seconds between consecutive firings of this hook
 * </ul>
 *
 * <h3>Quick start</h3>
 * <pre>{@code
 * // Simple Runnable — fires once heap is above 80 %, at most every 60 s
 * HeapWatermark.onHeapAbove(0.80).run(() -> cache.clear());
 *
 * // Full-GC confirmation before firing, custom cooldown
 * HeapWatermark.onHeapAbove(0.90).doFullGcFirst().cooldown(30).run(() -> dumpHeap());
 *
 * // Listener receives heap stats
 * HookToken tok = HeapWatermark.onHeapAbove(0.75)
 *     .call((pct, used, cap) -> log("heap " + pct + "% used"));
 *
 * // Later, remove the hook
 * tok.cancel();
 * }</pre>
 *
 * <p>Requires {@code -agentpath:libheap_watermark_hooks.dylib} at JVM startup.
 * The agent auto-adds the API jar to the boot class path, so this class is
 * visible regardless of the application class loader.
 *
 * <p><b>Thread safety:</b> all public methods are thread-safe.
 * Callbacks run on a JVM-internal thread — keep them short and non-blocking.
 */
public final class HeapWatermark {

    // ── public types ──────────────────────────────────────────────────────────

    /**
     * Callback that receives heap statistics when a watermark is crossed.
     */
    @FunctionalInterface
    public interface Listener {
        /**
         * @param heapPct      current heap usage as a percentage (0–100)
         * @param usedBytes    bytes currently in use
         * @param capacityBytes total committed heap bytes
         */
        void onWatermark(double heapPct, long usedBytes, long capacityBytes);
    }

    /**
     * Cancellable handle returned by {@link Builder#run} and {@link Builder#call}.
     * Call {@link #cancel()} to remove the hook permanently.
     */
    public static final class HookToken {
        private final int id;
        HookToken(int id) { this.id = id; }

        /** Remove this hook. Safe to call multiple times. */
        public void cancel() { HeapWatermark.cancel(id); }

        @Override public String toString() { return "HookToken#" + id; }
    }

    /**
     * Fluent builder — start with {@link HeapWatermark#onHeapAbove(double)}.
     */
    public static final class Builder {
        private final double thresholdFraction;
        private boolean      doFullGc    = false;
        private int          cooldownSec = 60;

        Builder(double fraction) {
            if (fraction <= 0.0 || fraction > 1.0)
                throw new IllegalArgumentException("threshold must be in (0, 1]: " + fraction);
            this.thresholdFraction = fraction;
        }

        /**
         * Trigger a full GC when the threshold is first crossed, then re-check.
         * The callback only fires if heap is still above the threshold after the full GC.
         */
        public Builder doFullGcFirst() { this.doFullGc = true; return this; }

        /**
         * Minimum seconds between consecutive firings of this hook (default: 60).
         */
        public Builder cooldown(int seconds) {
            if (seconds < 0) throw new IllegalArgumentException("cooldown must be >= 0");
            this.cooldownSec = seconds;
            return this;
        }

        /** Register a simple {@link Runnable} callback. */
        public HookToken run(Runnable hook) {
            if (hook == null) throw new NullPointerException("hook");
            return addHook(thresholdFraction, doFullGc, cooldownSec,
                (pct, used, cap) -> hook.run());
        }

        /** Register a {@link Listener} that receives heap statistics. */
        public HookToken call(Listener listener) {
            if (listener == null) throw new NullPointerException("listener");
            return addHook(thresholdFraction, doFullGc, cooldownSec, listener);
        }
    }

    // ── public API ────────────────────────────────────────────────────────────

    /**
     * Begin building a hook that fires when heap usage exceeds {@code fraction}
     * of max heap.
     *
     * @param fraction  threshold in {@code (0, 1]}, e.g. {@code 0.8} for 80 %
     */
    public static Builder onHeapAbove(double fraction) {
        return new Builder(fraction);
    }

    /**
     * Shorthand for {@code onHeapAbove(fraction).run(hook)}.
     * Fires when heap exceeds {@code fraction}; cooldown 60 s, no full GC.
     */
    public static HookToken register(double fraction, Runnable hook) {
        return onHeapAbove(fraction).run(hook);
    }

    /**
     * Shorthand with explicit fullGcFirst flag.
     */
    public static HookToken register(double fraction, boolean fullGcFirst, Runnable hook) {
        Builder b = onHeapAbove(fraction);
        if (fullGcFirst) b.doFullGcFirst();
        return b.run(hook);
    }

    /** Returns the number of currently registered (non-cancelled) hooks. */
    public static synchronized int hookCount() {
        int n = 0;
        for (HookEntry e : hooks) if (!e.cancelled) n++;
        return n;
    }

    // ── internal state ────────────────────────────────────────────────────────

    private static final List<HookEntry>  hooks   = new ArrayList<>();
    private static final AtomicInteger    nextId  = new AtomicInteger(0);

    private static synchronized HookToken addHook(double fraction, boolean fullGc,
                                                    int cooldown, Listener listener) {
        int id = nextId.getAndIncrement();
        hooks.add(new HookEntry(id, fraction * 100.0, fullGc, cooldown, listener));
        return new HookToken(id);
    }

    private static synchronized void cancel(int id) {
        for (HookEntry e : hooks) {
            if (e.id == id) { e.cancelled = true; return; }
        }
    }

    // ── native agent callbacks (package-private) ─────────────────────────────

    /**
     * Called by the native agent after every GC.
     * Returns indices of hooks whose threshold is met and cooldown has elapsed.
     */
    static synchronized int[] checkWatermarks(double heapPct) {
        long nowSec = System.currentTimeMillis() / 1000;
        int[] buf = new int[hooks.size()];
        int n = 0;
        for (int i = 0; i < hooks.size(); i++) {
            HookEntry e = hooks.get(i);
            if (!e.cancelled && heapPct >= e.thresholdPct
                    && (nowSec - e.lastFireSec) >= e.cooldownSec)
                buf[n++] = i;
        }
        return n == buf.length ? buf : java.util.Arrays.copyOf(buf, n);
    }

    /** Returns true if the hook at list index {@code index} wants a full GC first. */
    static boolean wantsFullGc(int index) {
        synchronized (HeapWatermark.class) {
            return index < hooks.size() && hooks.get(index).fullGcFirst;
        }
    }

    /**
     * Called by the native agent to fire hook at list index {@code index}.
     * Passes actual heap stats to the listener.
     */
    static void fire(int index, double heapPct, long usedBytes, long capacityBytes) {
        Listener listener;
        synchronized (HeapWatermark.class) {
            if (index >= hooks.size()) return;
            HookEntry e = hooks.get(index);
            if (e.cancelled) return;
            e.lastFireSec = System.currentTimeMillis() / 1000;
            listener = e.listener;
        }
        listener.onWatermark(heapPct, usedBytes, capacityBytes);
    }

    // ── entry ─────────────────────────────────────────────────────────────────

    private static final class HookEntry {
        final int      id;
        final double   thresholdPct;
        final boolean  fullGcFirst;
        final int      cooldownSec;
        final Listener listener;
        long           lastFireSec = 0;
        boolean        cancelled   = false;

        HookEntry(int id, double thresholdPct, boolean fullGcFirst,
                  int cooldownSec, Listener listener) {
            this.id           = id;
            this.thresholdPct = thresholdPct;
            this.fullGcFirst  = fullGcFirst;
            this.cooldownSec  = cooldownSec;
            this.listener     = listener;
        }
    }
}
