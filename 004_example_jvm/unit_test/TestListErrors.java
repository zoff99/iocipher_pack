import info.guardianproject.iocipher.File;
import info.guardianproject.iocipher.VirtualFileSystem;

/**
 * File.list() must return null if a directory can not be listed. An empty
 * list would look like all files are gone.
 */
public class TestListErrors {

    public static void run() {
        System.out.println("\n--- Test: List Errors ---");
        VirtualFileSystem vfs = IOCipherUnitTest.vfs;
        File dir = new File("/list_errors");
        File file = new File("/list_errors/file.txt");
        try {
            dir.mkdir();
            String[] names = dir.list();
            IOCipherUnitTest.assertCondition("empty directory gives an empty list",
                    names != null && names.length == 0);

            file.createNewFile();
            IOCipherUnitTest.assertCondition("list of a file is null", file.list() == null);
            IOCipherUnitTest.assertCondition("list of a missing directory is null",
                    new File("/list_errors/missing").list() == null);

            // without this table every read of the database fails
            vfs.rawQuery("ALTER TABLE meta_data RENAME TO meta_data_hidden");
            try {
                IOCipherUnitTest.assertCondition("list is null when the database fails",
                        dir.list() == null);
                IOCipherUnitTest.assertCondition("listFiles is null when the database fails",
                        dir.listFiles() == null);
            } finally {
                vfs.rawQuery("ALTER TABLE meta_data_hidden RENAME TO meta_data");
            }

            names = dir.list();
            IOCipherUnitTest.assertCondition("list works again after the error",
                    names != null && names.length == 1);

            file.delete();
            dir.delete();
        } catch (Exception e) {
            IOCipherUnitTest.assertCondition("List Errors test failed with exception", false);
            e.printStackTrace();
        }
    }
}
