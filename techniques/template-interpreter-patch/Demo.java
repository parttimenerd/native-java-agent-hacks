public class Demo {
    public static void main(String[] args) throws Exception {
        // A loop so the interpreter executes iconst_0 (bytecode 3) many times.
        int sum = 0;
        for (int i = 0; i < 1000; i++) {
            sum += i;
        }
        System.out.println("sum(0..999) = " + sum);
    }
}
