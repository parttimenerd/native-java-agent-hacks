/**
 * Tiny "payment service" for the 5-minute meetup demo.
 *
 *   java Checkout run    do some JIT-worthy work, trigger two GCs, exit
 *   java Checkout wait   same, then keep running (so we can jcmd a heap dump)
 *
 * The card number is assembled at run time, so it only exists in the Java
 * heap (as the String's byte[]), never as a class-file constant.
 */
public class Checkout {

    static String cardNumber;

    public static void main(String[] args) throws Exception {
        cardNumber = String.join("-", "4111", "1111", "1111", "1" + 111);
        System.out.println("card on file: " + cardNumber);

        long total = 0;
        for (int i = 0; i < 2_000_000; i++) total += price(i);   // gets JIT-compiled
        System.out.println("total: " + total);
        System.gc();
        System.gc();

        if (args.length > 0 && args[0].equals("wait")) {
            System.out.println("READY pid=" + ProcessHandle.current().pid());
            Thread.sleep(Long.MAX_VALUE);
        }
    }

    static long price(int item) {
        return (item % 97) * 3 + 1;
    }
}
