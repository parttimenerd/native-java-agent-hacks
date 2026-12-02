public class OsrDemo {
    // A long-running loop in main triggers OSR: the method never returns to a
    // normal call site, so the JVM OSR-compiles the loop body in place.
    public static void main(String[] args) {
        long s = 0;
        for (long i = 0; i < 20000000L; i++) {
            s += (i * 3) ^ (s >>> 2);
        }
        System.out.println("OsrDemo done " + s);
    }
}
