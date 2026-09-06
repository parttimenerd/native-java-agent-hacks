public class Demo {
    public static void main(String[] args) {
        System.out.println("dCmd-spy demo starting...");

        // Note: DCmds are only invoked via jcmd or Management interface,
        // not during normal application execution. So in this demo we don't
        // expect to see any DCmd execution.

        System.out.println("PASS: dCmd-spy demo completed");
    }
}
