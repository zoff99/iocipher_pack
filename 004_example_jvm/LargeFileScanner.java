import java.util.ArrayList;
import java.util.List;

import info.guardianproject.iocipher.File;

/**
 * LargeFileScanner
 *
 * A small helper class for the FileManager example app.
 *
 * It walks through the IOCipher virtual filesystem (VFS) recursively,
 * starting at a given directory, and collects every file that is LARGER
 * than a given size limit.
 *
 * The result is one single flat list of files (no tree structure).
 * Every File object in the list knows its own full path, so the list
 * can be shown directly in a table.
 *
 * This class contains no GUI code. That keeps it easy to read, easy to
 * reuse, and easy to test (see unit_test/TestLargeFileScanner.java).
 */
public class LargeFileScanner
{
    /**
     * The size limit used by the "Large Files" button in FileManager.
     * A file must be strictly LARGER than this value to be listed.
     * A file that is exactly this size is NOT listed.
     *
     * 100 MByte = 100 * 1024 * 1024 bytes.
     *
     * The "L" behind each number tells Java to calculate with "long"
     * values, so the multiplication cannot overflow.
     */
    public static final long LARGE_FILE_MIN_BYTES = 100L * 1024L * 1024L;

    /**
     * Scans startDir and ALL of its subdirectories (recursively) and
     * returns every file whose size is strictly greater than minSizeBytes.
     *
     * The returned list is flat: files from all subdirectories are mixed
     * into one single list, sorted with the biggest file first.
     *
     * If startDir is null, does not exist, or cannot be read, an empty
     * list is returned. This method does not throw exceptions for
     * unreadable directories; it simply skips them and writes a DEBUG
     * line to the console.
     *
     * @param startDir     the directory where the scan starts (e.g. "/")
     * @param minSizeBytes the size limit in bytes (file must be bigger)
     * @return flat list of large files, biggest file first
     */
    public static List<File> scanForLargeFiles(File startDir, long minSizeBytes)
    {
        List<File> foundFiles = new ArrayList<File>();

        // Step 1: walk the whole directory tree and collect large files.
        collectLargeFiles(startDir, minSizeBytes, foundFiles);

        // Step 2: sort the flat list so that the biggest file comes first.
        // Long.compare(a, b) is negative when a is smaller than b.
        // We compare fileB against fileA (reversed) to get biggest first.
        foundFiles.sort((fileA, fileB) -> Long.compare(fileB.length(), fileA.length()));

        return foundFiles;
    }

    /**
     * Private helper that does the actual recursive walk.
     *
     * It looks at every child of "dir":
     *  - If the child is a directory, the helper calls itself with that
     *    child (this is the recursion, the same pattern that FileManager
     *    already uses in deleteRecursive()).
     *  - If the child is a file and it is big enough, it is added to the
     *    shared result list "foundFiles".
     *
     * Every risky VFS call is wrapped in try/catch, so one broken or
     * unreadable directory does not abort the whole scan.
     *
     * @param dir          the directory to look at right now
     * @param minSizeBytes the size limit in bytes (file must be bigger)
     * @param foundFiles   the shared result list that we append to
     */
    private static void collectLargeFiles(File dir, long minSizeBytes, List<File> foundFiles)
    {
        if (dir == null)
        {
            return;
        }

        // listFiles() talks to the native VFS code, so it can fail.
        // It also returns null when "dir" is not a directory or cannot
        // be read. Both cases are handled safely below.
        File[] children = null;
        try
        {
            children = dir.listFiles();
        }
        catch (Exception e)
        {
            System.out.println("DEBUG: LargeFileScanner: could not list directory: "
                    + dir.getAbsolutePath() + " (" + e.getMessage() + ")");
        }

        if (children == null)
        {
            return;
        }

        for (File child : children)
        {
            try
            {
                if (child.isDirectory())
                {
                    // Go deeper: scan this subdirectory the same way.
                    collectLargeFiles(child, minSizeBytes, foundFiles);
                }
                else if (child.isFile())
                {
                    long sizeBytes = child.length();
                    if (sizeBytes > minSizeBytes)
                    {
                        foundFiles.add(child);
                    }
                }
            }
            catch (Exception e)
            {
                // Skip this one child, but keep scanning the rest.
                System.out.println("DEBUG: LargeFileScanner: skipping child: "
                        + child.getAbsolutePath() + " (" + e.getMessage() + ")");
            }
        }
    }
}
