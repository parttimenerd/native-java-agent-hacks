public class Demo {

    static native String watcherSummary();

    static class Inner {
        static int value() { return 7; }
    }

    public static void main(String[] args) throws Exception {
        System.out.println("redefine-watcher demo");
        Class.forName("Demo$Inner");
        int v = Inner.value();
        String summary = watcherSummary();
        System.out.println("inner value=" + v);
        System.out.println("WATCHER-SUMMARY " + summary);
        boolean pass = summary.contains("loaded=") && summary.contains("policy=no-redefine");
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}