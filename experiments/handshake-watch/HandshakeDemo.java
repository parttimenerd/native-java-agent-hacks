/**
 * handshake-watch demo: deterministically causes one all-threads handshake.
 *
 * sum(Shape) is JIT-compiled while Square is the only loaded Shape subclass,
 * so the compiler devirtualizes area() under a class-hierarchy (CHA)
 * dependency. Loading Circle afterwards invalidates that dependency and the
 * JVM deoptimizes the dependent code with a VM_HandshakeAllThreads operation.
 *
 * If JFR or a JVMTI sampler is active, more handshakes show up on top.
 */
public class HandshakeDemo {
    static abstract class Shape { abstract int area(); }
    static final class Square extends Shape { int area() { return 4; } }
    static final class Circle extends Shape { int area() { return 3; } }

    static int sum(Shape s, int n) {
        int t = 0;
        for (int i = 0; i < n; i++) t += s.area();
        return t;
    }

    public static void main(String[] args) throws Exception {
        Shape square = new Square();
        long t = 0;
        for (int i = 0; i < 20_000; i++) t += sum(square, 100); // JIT-compile sum()
        Thread.sleep(200); // let the background compile finish

        // Loading the second subclass breaks the CHA assumption -> deopt handshake.
        Shape circle = (Shape) Class.forName("HandshakeDemo$Circle")
                .getDeclaredConstructor().newInstance();
        t += sum(circle, 100);
        System.out.println("HandshakeDemo done " + t);
    }
}
