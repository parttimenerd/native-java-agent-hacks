/**
 * TestNPE: exercises NullPointerException in different ways.
 * Usage: java TestNPE <mode>
 *   mode 0: NPE from field access on null
 *   mode 1: NPE from method call on null (same, but different bytecode path)
 *   mode 2: NPE suppression demo
 */
public class TestNPE {
    static String field = null;

    public static void main(String[] args) throws Exception {
        int mode = args.length > 0 ? Integer.parseInt(args[0]) : 0;
        System.out.println("TestNPE starting in mode " + mode);

        // Give VMInit time to install the hook
        // (VMInit fires before main, but this ensures the output is readable)
        System.err.flush();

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

    static int triggerNPE() {
        String s = null;
        // This will cause a NullPointerException (null.length() via interpreter)
        return s.length();
    }
}
