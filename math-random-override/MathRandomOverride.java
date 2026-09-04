/**
 * MathRandomOverride — Java API for the math_random_override JVMTI agent.
 *
 * The agent must be loaded with:
 *   -agentpath:/path/to/libmath_random_override.dylib[=step]
 *
 * While the agent is loaded, every call to Math.random() returns the next value
 * from a deterministic counter: n * step (mod 1.0), starting from 0.
 *
 * Default step: 0.001 → sequence: 0.0, 0.001, 0.002, ..., 0.999, 0.0, ...
 */
public class MathRandomOverride {
    /** Reset the counter to seed (next Math.random() = seed * step mod 1.0). */
    public static native void setSeed(long seed);

    /** Set the increment per call (default: 0.001). Must be in (0, 1). */
    public static native void setStep(double step);

    /** Returns the total number of Math.random() calls intercepted so far. */
    public static native long getCallCount();

    /** Peek at the next value that Math.random() will return, without advancing. */
    public static native double nextDeterministic();

    public static void main(String[] args) throws Exception {
        System.out.println("=== MathRandomOverride demo ===");
        System.out.println("Default sequence (step=0.001):");
        for (int i = 0; i < 5; i++)
            System.out.printf("  Math.random() = %.4f%n", Math.random());

        System.out.println("Call count: " + getCallCount());

        System.out.println("\nReset to seed=0, step=0.1:");
        setSeed(0);
        setStep(0.1);
        for (int i = 0; i < 5; i++)
            System.out.printf("  Math.random() = %.4f%n", Math.random());

        System.out.println("\nPeek at next: " + nextDeterministic());
        System.out.println("After peek, Math.random() = " + Math.random()
            + " (same as peek)");

        System.out.println("\nCall count: " + getCallCount());
        System.out.println("=== Done ===");
    }
}
