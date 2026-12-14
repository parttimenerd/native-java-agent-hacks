/**
 * Driver for the jni-field-read agent.  The agent overwrote this thread's
 * private Thread.name field via JNI SetObjectField during VMInit; getName()
 * reads that field, so it proves the native write is visible to Java.
 */
public class Demo {
    static final String EXPECTED = "jni-field-write";

    public static void main(String[] args) {
        String name = Thread.currentThread().getName();
        System.out.println("Demo: main thread name = " + name);
        if (!EXPECTED.equals(name)) {
            System.out.println("DEMO-FAIL: expected '" + EXPECTED + "' (is the agent loaded?)");
            System.exit(1);
        }
        System.out.println("DEMO-PASS");
    }
}
