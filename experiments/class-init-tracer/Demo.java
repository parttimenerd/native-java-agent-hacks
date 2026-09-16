public class Demo {
    static {
        Helper.touch();
    }

    private static native String classInitSummary();

    static class Helper {
        static void touch() {
            String s = Nested.VALUE;
            if (s == null) throw new IllegalStateException();
        }
    }

    static class Nested {
        static final String VALUE = "ready";
    }

    public static void main(String[] args) throws Exception {
        Class.forName("java.util.HashMap");
        Class.forName("java.util.ArrayList");
        String summary = classInitSummary();
        System.out.println("CLASS-INIT-TRACER " + summary);

        if (!summary.contains("loaded=") || !summary.contains("prepared=") || !summary.contains("mode=observe-only")) {
            throw new AssertionError("unexpected summary: " + summary);
        }
        System.out.println("DEMO-PASS");
    }
}