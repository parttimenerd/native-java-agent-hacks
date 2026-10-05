public class HandshakeDemo {
    public static void main(String[] args) throws Exception {
        // Do enough work that the JVM is alive while JFR (if enabled) drives
        // all-threads handshakes from its sampler/periodic tasks.
        long t = 0;
        for (int i = 0; i < 500000; i++) t += i * (long) Math.sqrt(i);
        Thread.sleep(300); // give JFR sampler a window to fire a handshake
        System.out.println("HandshakeDemo done " + t);
    }
}
