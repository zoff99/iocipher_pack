import info.guardianproject.iocipher.File;
import info.guardianproject.iocipher.FileInputStream;
import info.guardianproject.iocipher.FileOutputStream;
import info.guardianproject.iocipher.RandomAccessFile;

/**
 * Opening a file must not change its "last modified" date. Only writing may
 * change it.
 */
public class TestOpenKeepsDate {

    private static final long OLD_DATE = 1000000000000L; // in the year 2001

    public static void run() {
        System.out.println("\n--- Test: Open Keeps Date ---");
        File file = new File("/open_keeps_date.txt");
        try {
            FileOutputStream out = new FileOutputStream(file);
            out.write(1);
            out.close();

            file.setLastModified(OLD_DATE);
            FileInputStream in = new FileInputStream(file);
            in.read();
            in.close();
            IOCipherUnitTest.assertCondition("FileInputStream keeps the date",
                    file.lastModified() == OLD_DATE);

            new RandomAccessFile(file, "r").close();
            IOCipherUnitTest.assertCondition("RandomAccessFile \"r\" keeps the date",
                    file.lastModified() == OLD_DATE);

            new RandomAccessFile(file, "rw").close();
            IOCipherUnitTest.assertCondition("RandomAccessFile \"rw\" without a write keeps the date",
                    file.lastModified() == OLD_DATE);

            out = new FileOutputStream(file, true);
            out.write(2);
            out.close();
            IOCipherUnitTest.assertCondition("writing changes the date",
                    file.lastModified() > OLD_DATE);

            file.setLastModified(OLD_DATE);
            new FileOutputStream(file).close();
            IOCipherUnitTest.assertCondition("emptying the file changes the date",
                    file.lastModified() > OLD_DATE);

            file.delete();
        } catch (Exception e) {
            IOCipherUnitTest.assertCondition("Open Keeps Date test failed with exception", false);
            e.printStackTrace();
        }
    }
}
