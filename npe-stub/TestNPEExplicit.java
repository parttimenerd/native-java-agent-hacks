/**
 * TestNPEExplicit: which NPEs does npe-stub mode 0 actually reach?
 *
 * Mode 0 swaps TemplateInterpreter::_throw_NullPointerException_entry — the
 * stub the interpreter resumes at after a null dereference *faults* (SIGSEGV).
 * Only NPEs created by that stub are translated. Run under -Xint.
 *
 * Each case prints one line "<case>: <exception class>" (a test contract —
 * tests/agents/test_npe_stub.py greps these verbatim):
 *   getfield  null-receiver field load — faults → stub → ArithmeticException
 *   explicit  `throw new NullPointerException()` — a real NPE object, no fault,
 *             never touches the stub → always NullPointerException
 *   invoke    null-receiver invokevirtual — on JDK 26+ the interpreter checks
 *             the receiver explicitly and throws without the stub → stays NPE
 *   divzero   a genuine `/ by zero` — ArithmeticException with or without agent
 */
public class TestNPEExplicit {
    int value;

    public static void main(String[] args) {
        report("getfield", TestNPEExplicit::fieldLoadOnNull);
        report("explicit", TestNPEExplicit::explicitThrow);
        report("invoke", TestNPEExplicit::invokeOnNull);
        report("divzero", TestNPEExplicit::divideByZero);
        System.out.println("TestNPEExplicit done");
    }

    static void report(String name, Runnable body) {
        try {
            body.run();
            System.out.println(name + ": no exception");
        } catch (Throwable t) {
            System.out.println(name + ": " + t.getClass().getName());
        }
    }

    static void fieldLoadOnNull() {
        TestNPEExplicit self = null;
        if (self.value == 42) System.out.println("unreachable");
    }

    static void explicitThrow() {
        throw new NullPointerException("explicit NPE");
    }

    static void invokeOnNull() {
        String s = null;
        if (s.length() == 42) System.out.println("unreachable");
    }

    static void divideByZero() {
        int zero = 0;
        if (1 / zero == 42) System.out.println("unreachable");
    }
}
