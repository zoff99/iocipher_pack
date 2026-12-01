import java.util.List;

import info.guardianproject.iocipher.File;
import info.guardianproject.iocipher.RandomAccessFile;

/**
 * Unit test for the LargeFileScanner helper class.
 *
 * It checks that the scanner:
 *  - walks directories recursively (files in nested subdirs are found)
 *  - returns one flat list (files from different dirs in the same list)
 *  - only returns files STRICTLY bigger than the limit (not equal)
 *  - sorts the result with the biggest file first
 *  - returns an empty list for empty, missing, or null directories
 *  - works with the real LARGE_FILE_MIN_BYTES limit used by FileManager
 *
 * Note: the last test creates a real file of LARGE_FILE_MIN_BYTES + 1
 * bytes inside the VFS using RandomAccessFile.setLength(). This takes a
 * few seconds and temporarily grows the test container by about that size.
 * The file is deleted again at the end of the test.
 */
public class TestLargeFileScanner
{
    public static void run()
    {
        System.out.println("\n--- Test: Large File Scanner (recursive flat list) ---");

        // -------------------------------------------------------------
        // Part 1: sanity check of the size limit constant.
        // The exact value may change (it is 100 MByte at the moment),
        // so only check that it is a positive whole number of MBytes.
        // -------------------------------------------------------------
        IOCipherUnitTest.assertCondition("Size limit is a positive whole number of MBytes",
                LargeFileScanner.LARGE_FILE_MIN_BYTES > 0
                && LargeFileScanner.LARGE_FILE_MIN_BYTES % (1024L * 1024L) == 0);

        // -------------------------------------------------------------
        // Part 2: build a small directory tree with known file sizes.
        //
        //   /scanner_test/small.bin          999 bytes  (too small)
        //   /scanner_test/exact.bin         1000 bytes  (exactly the limit)
        //   /scanner_test/big.bin           1001 bytes  (big enough)
        //   /scanner_test/sub/deeper/huge.bin 4096 bytes (big enough)
        //   /scanner_test/emptydir/          (no files at all)
        //
        // We scan with a small limit of 1000 bytes, so the test runs
        // fast and we can check the "strictly bigger" rule exactly.
        // -------------------------------------------------------------
        File testDir = new File("/scanner_test");
        File subDir = new File(testDir, "sub");
        File deeperDir = new File(subDir, "deeper");
        File emptyDir = new File(testDir, "emptydir");

        try
        {
            testDir.mkdirs();
            subDir.mkdirs();
            deeperDir.mkdirs();
            emptyDir.mkdirs();

            createFileWithSize(new File(testDir, "small.bin"), 999);
            createFileWithSize(new File(testDir, "exact.bin"), 1000);
            createFileWithSize(new File(testDir, "big.bin"), 1001);
            createFileWithSize(new File(deeperDir, "huge.bin"), 4096);
        }
        catch (Exception e)
        {
            IOCipherUnitTest.assertCondition("Scanner test tree could be created", false);
            e.printStackTrace();
        }

        // -------------------------------------------------------------
        // Part 3: scan the tree with a limit of 1000 bytes.
        // Expected result: exactly big.bin (1001) and huge.bin (4096).
        // -------------------------------------------------------------
        List<File> found = LargeFileScanner.scanForLargeFiles(testDir, 1000);

        IOCipherUnitTest.assertCondition("Scanner finds exactly 2 large files", found.size() == 2);

        boolean foundBig = false;
        boolean foundHuge = false;
        boolean foundExact = false;
        boolean foundSmall = false;
        for (File f : found)
        {
            if (f.getAbsolutePath().equals("/scanner_test/big.bin"))
            {
                foundBig = true;
            }
            if (f.getAbsolutePath().equals("/scanner_test/sub/deeper/huge.bin"))
            {
                foundHuge = true;
            }
            if (f.getAbsolutePath().equals("/scanner_test/exact.bin"))
            {
                foundExact = true;
            }
            if (f.getAbsolutePath().equals("/scanner_test/small.bin"))
            {
                foundSmall = true;
            }
        }

        IOCipherUnitTest.assertCondition("Flat list contains file from top directory", foundBig);
        IOCipherUnitTest.assertCondition("Flat list contains file from nested subdirectory (recursive)", foundHuge);
        IOCipherUnitTest.assertCondition("File exactly at the limit is NOT listed (strictly bigger)", !foundExact);
        IOCipherUnitTest.assertCondition("File below the limit is NOT listed", !foundSmall);

        boolean biggestFirst = false;
        if (found.size() == 2)
        {
            biggestFirst = found.get(0).length() >= found.get(1).length();
        }
        IOCipherUnitTest.assertCondition("Result list is sorted biggest file first", biggestFirst);

        // -------------------------------------------------------------
        // Part 4: empty, missing, and null directories must return an
        // empty list and must not throw an exception.
        // -------------------------------------------------------------
        List<File> emptyResult = LargeFileScanner.scanForLargeFiles(emptyDir, 1000);
        IOCipherUnitTest.assertCondition("Empty directory returns empty list", emptyResult.isEmpty());

        List<File> missingResult = LargeFileScanner.scanForLargeFiles(new File("/scanner_test_does_not_exist"), 1000);
        IOCipherUnitTest.assertCondition("Missing directory returns empty list", missingResult.isEmpty());

        List<File> nullResult = LargeFileScanner.scanForLargeFiles(null, 1000);
        IOCipherUnitTest.assertCondition("null directory returns empty list", nullResult.isEmpty());

        // -------------------------------------------------------------
        // Part 5: clean up the small test tree.
        // -------------------------------------------------------------
        deleteTree(testDir);
        IOCipherUnitTest.assertCondition("Small scanner test tree cleaned up", !testDir.exists());

        // -------------------------------------------------------------
        // Part 6: real size limit test.
        // Create one file that is LARGE_FILE_MIN_BYTES + 1 bytes big and
        // scan with the real limit used by the FileManager.
        // This writes about that many bytes into the test container and
        // takes a few seconds.
        // -------------------------------------------------------------
        File realDir = new File("/scanner_real_limit");
        File realBigFile = new File(realDir, "really_big.bin");
        try
        {
            realDir.mkdirs();
            createFileWithSize(realBigFile, LargeFileScanner.LARGE_FILE_MIN_BYTES + 1);

            List<File> realFound = LargeFileScanner.scanForLargeFiles(realDir, LargeFileScanner.LARGE_FILE_MIN_BYTES);
            IOCipherUnitTest.assertCondition("Real size limit finds exactly 1 file", realFound.size() == 1);

            boolean correctFile = false;
            if (realFound.size() == 1)
            {
                correctFile = realFound.get(0).getAbsolutePath().equals("/scanner_real_limit/really_big.bin");
            }
            IOCipherUnitTest.assertCondition("Real size limit scan found the correct file", correctFile);
        }
        catch (Exception e)
        {
            IOCipherUnitTest.assertCondition("Real size limit scanner test failed with exception", false);
            e.printStackTrace();
        }
        finally
        {
            deleteTree(realDir);
        }
    }

    /**
     * Helper: creates a VFS file and gives it exactly "sizeBytes" bytes
     * using RandomAccessFile.setLength(). This is much faster than
     * writing the bytes one by one.
     */
    private static void createFileWithSize(File f, long sizeBytes) throws Exception
    {
        f.createNewFile();
        RandomAccessFile raf = new RandomAccessFile(f, "rw");
        try
        {
            raf.setLength(sizeBytes);
        }
        finally
        {
            raf.close();
        }
    }

    /**
     * Helper: deletes a file or a whole directory tree from the VFS.
     * Directories are deleted after their children (same pattern as
     * FileManager.deleteRecursive()).
     */
    private static void deleteTree(File f)
    {
        if (f == null)
        {
            return;
        }

        try
        {
            if (f.isDirectory())
            {
                File[] children = f.listFiles();
                if (children != null)
                {
                    for (File child : children)
                    {
                        deleteTree(child);
                    }
                }
            }
            f.delete();
        }
        catch (Exception e)
        {
            System.out.println("DEBUG: TestLargeFileScanner cleanup problem: " + e.getMessage());
        }
    }
}
