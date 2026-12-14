/**
 * TestNPE: throws a NullPointerException from a callee frame and reports what
 * the caller's catch blocks actually see, so each npe-stub mode is observable:
 *   mode 0 → "Caught ArithmeticException"      (interpreter stub swap, -Xint)
 *   mode 1 → "Caught IllegalStateException"    (markWord narrowKlass surgery)
 *   no agent / unaffected path → "Caught NullPointerException"
 *
 * Usage: java TestNPE <mode>   (<mode> is printed for context only)
 *
 * The NPE is a null-receiver field access: that path faults with SIGSEGV and
 * resumes at TemplateInterpreter::_throw_NullPointerException_entry, the slot
 * mode 0 swaps. A null-receiver invokevirtual uses a separate explicit-check
 * path on recent JVMs and would not exercise the stub.
 */
public class TestNPE {

    public static void main(String[] args) throws Exception {
        int mode = args.length > 0 ? Integer.parseInt(args[0]) : 0;
        System.out.println("TestNPE starting in mode " + mode);

        try {
            triggerNPE();
            System.out.println("No exception thrown (suppressed?!)");
        } catch (NullPointerException e) {
            System.out.println("Caught NullPointerException: " + e.getMessage());
            e.printStackTrace(System.out);
        } catch (ArithmeticException e) {
            System.out.println("Caught ArithmeticException: " + e.getMessage()
                + " [NPE was replaced with ArithmeticException!]");
            e.printStackTrace(System.out);
        } catch (IllegalStateException e) {
            System.out.println("Caught IllegalStateException: " + e.getMessage()
                + " [NPE was replaced with IllegalStateException!]");
            e.printStackTrace(System.out);
        } catch (Throwable t) {
            System.out.println("Caught unexpected: " + t.getClass().getName() + ": " + t.getMessage());
            t.printStackTrace(System.out);
        }

        System.out.println("TestNPE finished normally");
    }

    int value;

    // Null-receiver field access: the interpreter faults and resumes at the
    // _throw_NullPointerException_entry stub that mode 0 redirects.
    static int triggerNPE() {
        TestNPE self = null;
        return self.value;
    }
}
