import info.guardianproject.iocipher.File;
import info.guardianproject.iocipher.FileInputStream;
import info.guardianproject.iocipher.FileOutputStream;
import info.guardianproject.iocipher.VirtualFileSystem;
import java.io.IOException;

/**
 * What an app sees when the container can not grow anymore, like with a
 * full disk. Saving must give an exception and must not lose old data.
 */
public class TestFullDatabase {

    private static final byte[] BIG_DATA = new byte[500 * 1000];

    // returns true if the file was saved without an exception
    private static boolean save(String path, byte[] data) {
        FileOutputStream out = null;
        try {
            out = new FileOutputStream(new File(path));
            out.write(data);
            return true;
        } catch (IOException e) {
            return false;
        } finally {
            try {
                if (out != null) {
                    out.close();
                }
            } catch (IOException e) {
                // the result of write() is already known
            }
        }
    }

    private static int readFirstByte(String path) throws IOException {
        FileInputStream in = new FileInputStream(new File(path));
        int value = in.read();
        in.close();
        return value;
    }

    public static void run() {
        System.out.println("\n--- Test: Full Database ---");
        VirtualFileSystem vfs = IOCipherUnitTest.vfs;
        try {
            save("/full_old.bin", new byte[] { 42 });

            // SQLite uses the current size if the number is too small
            vfs.compact();
            vfs.rawQuery("PRAGMA max_page_count = 1");

            IOCipherUnitTest.assertCondition("saving throws an exception when full",
                    !save("/full_big.bin", BIG_DATA));
            IOCipherUnitTest.assertCondition("reading still works when full",
                    readFirstByte("/full_old.bin") == 42);

            boolean thrown = false;
            vfs.beginTransaction();
            try {
                save("/full_small.bin", new byte[] { 1 });
                save("/full_big2.bin", BIG_DATA);
                vfs.completeTransaction();
            } catch (IllegalStateException e) {
                thrown = true;
            }
            IOCipherUnitTest.assertCondition("completeTransaction throws an exception when full", thrown);

            vfs.rawQuery("PRAGMA max_page_count = 100000000");
            IOCipherUnitTest.assertCondition("nothing of the failed transaction is stored",
                    !new File("/full_small.bin").exists());
            IOCipherUnitTest.assertCondition("saving works again when not full",
                    save("/full_big.bin", BIG_DATA));
            IOCipherUnitTest.assertCondition("saved file has the full size",
                    new File("/full_big.bin").length() == BIG_DATA.length);

            new File("/full_old.bin").delete();
            new File("/full_big.bin").delete();
            new File("/full_big2.bin").delete();
        } catch (Exception e) {
            IOCipherUnitTest.assertCondition("Full Database test failed with exception", false);
            e.printStackTrace();
        }
    }
}
