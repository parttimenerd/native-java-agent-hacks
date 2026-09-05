public class SafepointLoggerDemo {
    public static void main(String[] args) throws Exception {
        System.out.println("SafepointLoggerDemo start");
        byte[][] arr = new byte[100][];
        for (int i = 0; i < 100; i++) {
            arr[i % 10] = new byte[1024 * 1024];
        }
        System.gc();
        Thread.sleep(100);
        System.out.println("SafepointLoggerDemo done");
    }
}
