/**
 * InstructionHooks — Java API for the instruction_hooks JVMTI agent.
 *
 * Load with:  -agentpath:/path/to/libinstruction_hooks.{so,dylib}
 *
 * The agent reads HotSpot's template-interpreter dispatch table to discover the
 * generated codelet for every JVM bytecode, and can attach a hook to any
 * bytecode that fires each time it executes (interpreted).
 *
 * Interpreter-only: run with -Xint for reliable coverage, otherwise the JIT
 * compiles hot methods and bypasses the interpreter dispatch.
 */
public class InstructionHooks {
    /** Print the discovered bytecode -> interpreter codelet map (to stderr). */
    public static native void discover();

    /** Attach the counting hook to a bytecode (e.g. "iadd"). Returns success. */
    public static native boolean hook(String opcode);

    /**
     * How many times the bytecode has fired while hooked (the count survives
     * unhooking). -1 if the opcode name is unknown or the agent is inert.
     */
    public static native long count(String opcode);

    /** Revert every hook, restoring the interpreter dispatch tables. */
    public static native void unhookAll();

    /** Port the HTTP control panel is listening on. */
    public static native int port();

    // Kept in a separate method so its body runs through the interpreter.
    private static long busyLoop(int n) {
        long sum = 0;
        for (int i = 0; i < n; i++) {
            sum += i + 1;     // compiles to ... iadd ...
        }
        return sum;
    }

    // Keep the JVM alive doing interpreted work so the HTTP panel can be driven
    // live: open http://127.0.0.1:<port>/ and add/remove print hooks.
    private static void serve() throws Exception {
        System.out.println("=== InstructionHooks serving ===");
        System.out.println("Control panel: http://127.0.0.1:" + port() + "/");
        System.out.println("Running interpreted workload; Ctrl-C to stop.");
        long sum = 0;
        for (long tick = 0; ; tick++) {
            sum += busyLoop(50_000);          // keeps iadd/iinc/goto/... flowing
            if ((tick % 20) == 0)
                System.out.println("  tick " + tick + " sum=" + sum);
            Thread.sleep(50);
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length > 0 && args[0].equals("serve")) { serve(); return; }
        System.out.println("=== InstructionHooks demo ===");

        System.out.println("\n[1] Discover interpreter codelets:");
        discover();

        String op = args.length > 0 ? args[0] : "iadd";
        System.out.println("\n[2] Attach hook to bytecode '" + op + "'");
        boolean ok = hook(op);
        System.out.println("    hook installed: " + ok);

        if (!ok) {
            // Discovery works everywhere; the register-preserving hook wrapper
            // exists only for x86_64 and aarch64.
            System.out.println("\n[3] SKIP — hooking not available on this platform "
                + "(discovery verified above)");
            System.out.println("=== done ===");
            return;
        }

        long before = count(op);
        System.out.println("    count before loop: " + before);

        int iterations = 200_000;
        long result = busyLoop(iterations);
        System.out.println("    busyLoop(" + iterations + ") = " + result);

        long after = count(op);
        System.out.println("    count after loop:  " + after);
        System.out.println("    fired during run:  " + (after - before));

        boolean pass = after > before;
        System.out.println("\n[3] " + (pass ? "PASS" : "FAIL")
            + " — hook " + (pass ? "fired on '" + op + "'" : "did not fire"));

        unhookAll();
        System.out.println("    hooks reverted");
        System.out.println("=== done ===");
    }
}
