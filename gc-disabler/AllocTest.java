public class AllocTest {
    public static void main(String[] args) throws Exception {
        System.out.println("AllocTest: starting allocation loop");
        long count = 0;
        // Allocate ~1 GB of garbage in small chunks
        for (int i = 0; i < 10_000_000; i++) {
            byte[] b = new byte[100];
            count += b.length;
            if (i % 1_000_000 == 0)
                System.out.println("  allocated " + (count / 1024 / 1024) + " MB so far");
        }
        System.out.println("AllocTest: done, total=" + count);
    }
}
