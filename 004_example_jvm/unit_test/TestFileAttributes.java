import info.guardianproject.iocipher.File;

public class TestFileAttributes {
    public static void run() {
        System.out.println("\n--- Test: File Attributes ---");
        try {
            File f = new File("/attributes_test.txt");
            if (f.exists()) f.delete();
            f.createNewFile();

            // Default permissions (IOCipher always returns true for these as permissions aren't enforced)
            IOCipherUnitTest.assertCondition("File is readable by default", f.canRead());
            IOCipherUnitTest.assertCondition("File is writable by default", f.canWrite());
            IOCipherUnitTest.assertCondition("File is executable by default", f.canExecute());

            // lastModified
            long time1 = f.lastModified();
            IOCipherUnitTest.assertCondition("lastModified is > 0 after creation", time1 > 0);
            
            // setLastModified
            long customTime = 1000000000000L; // Sep 9, 2001
            IOCipherUnitTest.assertCondition("setLastModified returns true", f.setLastModified(customTime));
            IOCipherUnitTest.assertCondition("lastModified is the new time", f.lastModified() == customTime);

            // IOCipher stores full seconds, the milliseconds are cut off
            f.setLastModified(customTime + 999);
            IOCipherUnitTest.assertCondition("lastModified is cut off to seconds", f.lastModified() == customTime);

            // 32 bit numbers end in the year 2038
            long year2100 = 4102444800000L;
            IOCipherUnitTest.assertCondition("setLastModified to year 2100 returns true", f.setLastModified(year2100));
            IOCipherUnitTest.assertCondition("lastModified is in year 2100", f.lastModified() == year2100);

            // directories have a time too
            File dir = new File("/attributes_test_dir");
            dir.mkdir();
            IOCipherUnitTest.assertCondition("setLastModified works for directories", dir.setLastModified(customTime));
            IOCipherUnitTest.assertCondition("lastModified of directory is the new time", dir.lastModified() == customTime);
            dir.delete();

            // a file that does not exist
            File missing = new File("/attributes_test_missing.txt");
            IOCipherUnitTest.assertCondition("setLastModified of missing file returns false", !missing.setLastModified(customTime));
            IOCipherUnitTest.assertCondition("setLastModified does not create the file", !missing.exists());
            IOCipherUnitTest.assertCondition("lastModified of missing file is 0", missing.lastModified() == 0);

            // setReadOnly
            // IOCipher may return true for setReadOnly but doesn't actually enforce read-only permissions.
            // canWrite() will still return true because the VFS doesn't track permission bits.
            boolean readOnlyResult = f.setReadOnly();
            IOCipherUnitTest.assertCondition("setReadOnly call succeeds (no-op)", readOnlyResult);
            IOCipherUnitTest.assertCondition("File is still writable (permissions not enforced)", f.canWrite());
            IOCipherUnitTest.assertCondition("File is still readable after setReadOnly", f.canRead());

            f.delete();
        } catch (Exception e) {
            IOCipherUnitTest.assertCondition("File Attributes test failed with exception", false);
            e.printStackTrace();
        }
    }
}
