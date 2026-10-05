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
 *   <li>threshold — fraction of the <i>committed</i> heap measured right after
 *       a GC (used/capacity, e.g. {@code 0.8} = 80 %). The denominator is the
 *       committed size, not {@code -Xmx}: with a small {@code -Xms} relative to
 *       {@code -Xmx}, high thresholds may fire at a small fraction of max heap.
 *       Pin {@code -Xms=-Xmx} if committed and max should coincide.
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
 * Callbacks run on a dedicated agent worker thread (never on the VMThread),
 * may allocate freely, but still serialize watermark dispatch — keep them
 * reasonably short.
 */
public final class HeapWatermark {

    // ── public types ──────────────────────────────────────────────────────────

    /**
     * Callback that receives heap statistics when a watermark is crossed.
     */
    @FunctionalInterface
    public interface Listener {
        /**
         * @param heapPct       current heap usage as a percentage (0–100)
         * @param usedBytes     bytes currently in use
         * @param capacityBytes total committed heap bytes
         */
        void onWatermark(double heapPct, long usedBytes, long capacityBytes);
    }

    /**
     * Cancellable handle returned by {@link Builder#run} and {@link Builder#call}.
     */
    public static final class HookToken {
        private final int id;
        HookToken(int id) { this.id = id; }

        /** Remove this hook permanently. Safe to call multiple times. */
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
     * Begin building a hook that fires when heap usage exceeds {@code fraction}.
     *
     * @param fraction  threshold in {@code (0, 1]}, e.g. {@code 0.8} for 80 %
     */
    public static Builder onHeapAbove(double fraction) {
        return new Builder(fraction);
    }

    /** Shorthand: fire when heap exceeds {@code fraction}; cooldown 60 s, no full GC. */
    public static HookToken register(double fraction, Runnable hook) {
        return onHeapAbove(fraction).run(hook);
    }

    /** Shorthand with explicit fullGcFirst flag. */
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

    private static final List<HookEntry> hooks  = new ArrayList<>();
    private static final AtomicInteger   nextId = new AtomicInteger(0);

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
     *
     * Returns an array of hook IDs (not list indices) whose threshold is met
     * and whose cooldown has elapsed. IDs are stable across list mutations.
     */
    static synchronized int[] checkWatermarks(double heapPct) {
        long nowNs = System.nanoTime();
        int[] buf = new int[hooks.size()];
        int n = 0;
        for (HookEntry e : hooks) {
            if (!e.cancelled
                    && heapPct >= e.thresholdPct
                    && (nowNs - e.lastFireNs) >= e.cooldownNs)
                buf[n++] = e.id;
        }
        return n == buf.length ? buf : java.util.Arrays.copyOf(buf, n);
    }

    /**
     * Returns true if the hook with the given ID wants a full GC first.
     * Returns false if the hook is not found or was cancelled.
     */
    static synchronized boolean wantsFullGc(int hookId) {
        for (HookEntry e : hooks) {
            if (e.id == hookId) return !e.cancelled && e.fullGcFirst;
        }
        return false;
    }

    /**
     * Called by the native agent to fire the hook with the given ID.
     * Looks up by stable hook ID, not list index.
     * Exceptions thrown by the listener are caught and logged to stderr.
     */
    static void fire(int hookId, double heapPct, long usedBytes, long capacityBytes) {
        Listener listener;
        synchronized (HeapWatermark.class) {
            listener = null;
            for (HookEntry e : hooks) {
                if (e.id == hookId) {
                    if (e.cancelled) return;
                    e.lastFireNs = System.nanoTime();
                    listener = e.listener;
                    break;
                }
            }
        }
        if (listener == null) return;
        try {
            listener.onWatermark(heapPct, usedBytes, capacityBytes);
        } catch (Throwable t) {
            System.err.println("[heap-watermark-hooks] listener for hook #" + hookId
                + " threw: " + t);
            t.printStackTrace(System.err);
        }
    }

    // ── hook entry ────────────────────────────────────────────────────────────

    private static final class HookEntry {
        final int      id;
        final double   thresholdPct;
        final boolean  fullGcFirst;
        final long     cooldownNs;    // stored as nanoseconds for nanoTime comparisons
        final Listener listener;
        // Accessed only while holding HeapWatermark.class monitor:
        long    lastFireNs = Long.MIN_VALUE / 2;  // ensures first check always passes
        volatile boolean cancelled = false;        // volatile: read in fire() outside lock

        HookEntry(int id, double thresholdPct, boolean fullGcFirst,
                  int cooldownSec, Listener listener) {
            this.id           = id;
            this.thresholdPct = thresholdPct;
            this.fullGcFirst  = fullGcFirst;
            this.cooldownNs   = (long) cooldownSec * 1_000_000_000L;
            this.listener     = listener;
        }
    }
}
