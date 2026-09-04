/**
 * Tests explicit vs implicit NPE to understand JVMTI_EVENT_EXCEPTION behavior.
 */
public class TestNPEExplicit {
    public static void main(String[] args) throws Exception {
        System.out.println("=== Test 1: explicit throw new NullPointerException() ===");
        try {
            throwExplicitNPE();
        } catch (Throwable t) {
            System.out.println("Caught: " + t.getClass().getName() + ": " + t.getMessage());
        }

        System.out.println("=== Test 2: implicit NPE (null dereference) ===");
        try {
            throwImplicitNPE();
        } catch (Throwable t) {
            System.out.println("Caught: " + t.getClass().getName() + ": " + t.getMessage());
        }

        System.out.println("=== Test 3: ArithmeticException (/ by zero) ===");
        try {
            throwArithmetic();
        } catch (Throwable t) {
            System.out.println("Caught: " + t.getClass().getName() + ": " + t.getMessage());
        }

        System.out.println("done");
    }

    static void throwExplicitNPE() {
        throw new NullPointerException("explicit NPE");
    }

    static void throwImplicitNPE() {
        String s = null;
        s.length();  // implicit NPE via SIGSEGV
    }

    static void throwArithmetic() {
        int x = 1 / 0;
    }
}
