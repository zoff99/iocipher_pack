import java.util.concurrent.CountDownLatch;

import info.guardianproject.iocipher.File;
import info.guardianproject.iocipher.RandomAccessFile;
import info.guardianproject.iocipher.VirtualFileSystem;

/**
 * Unit test for clean unmount: no "-wal" / "-shm" files left behind.
 *
 * IOCipher uses SQLite in WAL mode. SQLite only removes the "-wal" and
 * "-shm" files next to the container when the LAST database connection
 * closes cleanly. libsqlfs opens one connection PER THREAD that uses
 * the VFS, so unmount must close the connections of ALL threads.
 *
 * This test reproduces the three typical Java situations:
 *  1. A worker thread that stays alive after its I/O (thread pool
 *     pattern, like FileManager's executor threads). It never calls
 *     detachThread().
 *  2. A worker thread that exits right after its I/O (its thread-local
 *     cleanup can race with the unmount).
 *  3. Everything on one single thread.
 *
 * After each unmount the host files "<db>-wal" and "<db>-shm" must be
 * gone, while the container itself must still exist. The VFS is
 * remounted after every case, so the following tests (and the test
 * harness shutdown) still work.
 *
 * This test must run LAST, because it unmounts and remounts the shared
 * test container.
 */
public class TestUnmountCleanup
{
    public static void run()
    {
        System.out.println("\n--- Test: Unmount Cleanup (no -wal / -shm left behind) ---");

        VirtualFileSystem vfs = IOCipherUnitTest.vfs;
        String password = IOCipherUnitTest.password;

        // -------------------------------------------------------------
        // Case 1: a worker thread does VFS I/O and STAYS ALIVE afterwards
        // (thread pool pattern). It does not call detachThread().
        // unmount must still close that thread's connection.
        // -------------------------------------------------------------
        final CountDownLatch ioDone = new CountDownLatch(1);
        final CountDownLatch release = new CountDownLatch(1);
        Thread worker = new Thread(new Runnable()
        {
            @Override
            public void run()
            {
                writeSmallFile("/unmount_cleanup_case1.bin");
                ioDone.countDown();
                try
                {
                    // stay alive like a thread-pool thread, but do NOT
                    // touch the VFS again after unmount
                    release.await();
                }
                catch (InterruptedException e)
                {
                    Thread.currentThread().interrupt();
                }
            }
        }, "unmount-cleanup-worker");
        worker.start();
        try
        {
            ioDone.await();
        }
        catch (InterruptedException e)
        {
            IOCipherUnitTest.assertCondition("Case 1 worker I/O finished", false);
        }

        unmountAndCheck(vfs, "live worker thread (pool pattern)");

        release.countDown();
        try
        {
            worker.join(5000);
        }
        catch (InterruptedException e)
        {
            IOCipherUnitTest.assertCondition("Case 1 worker thread joined", false);
        }
        remount(vfs, password);
        new File("/unmount_cleanup_case1.bin").delete();

        // -------------------------------------------------------------
        // Case 2: a worker thread does VFS I/O and EXITS before unmount.
        // Its thread-local cleanup races with the unmount; unmount must
        // win or wait, but never leave the connection open.
        // -------------------------------------------------------------
        Thread shortWorker = new Thread(new Runnable()
        {
            @Override
            public void run()
            {
                writeSmallFile("/unmount_cleanup_case2.bin");
            }
        }, "unmount-cleanup-short-worker");
        shortWorker.start();
        try
        {
            shortWorker.join(5000);
        }
        catch (InterruptedException e)
        {
            IOCipherUnitTest.assertCondition("Case 2 worker thread joined", false);
        }

        unmountAndCheck(vfs, "exited worker thread (cleanup race)");
        remount(vfs, password);
        new File("/unmount_cleanup_case2.bin").delete();

        // -------------------------------------------------------------
        // Case 3: everything on one single thread (the simple case).
        // -------------------------------------------------------------
        writeSmallFile("/unmount_cleanup_case3.bin");
        unmountAndCheck(vfs, "single thread");
        remount(vfs, password);
        new File("/unmount_cleanup_case3.bin").delete();

        // leave the VFS mounted for the test harness shutdown
        IOCipherUnitTest.assertCondition("VFS remounted for harness shutdown", vfs.isMounted());
    }

    /**
     * Unmounts the VFS and checks the host files:
     * the container must still exist, but "<db>-wal" and "<db>-shm"
     * must be gone (all connections closed cleanly).
     */
    private static void unmountAndCheck(VirtualFileSystem vfs, String caseLabel)
    {
        String dbPath = IOCipherUnitTest.dbPath;
        try
        {
            vfs.unmount();
        }
        catch (Exception e)
        {
            IOCipherUnitTest.assertCondition("Unmount succeeded (" + caseLabel + ")", false);
            e.printStackTrace();
            return;
        }

        boolean walLeft = new java.io.File(dbPath + "-wal").exists();
        boolean shmLeft = new java.io.File(dbPath + "-shm").exists();
        boolean dbLeft = new java.io.File(dbPath).exists();

        IOCipherUnitTest.assertCondition("No -wal file left after unmount (" + caseLabel + ")", !walLeft);
        IOCipherUnitTest.assertCondition("No -shm file left after unmount (" + caseLabel + ")", !shmLeft);
        IOCipherUnitTest.assertCondition("Container file still exists after unmount (" + caseLabel + ")", dbLeft);
    }

    /** Mounts the existing test container again for the next case. */
    private static void remount(VirtualFileSystem vfs, String password)
    {
        try
        {
            vfs.mount(password);
        }
        catch (Exception e)
        {
            IOCipherUnitTest.assertCondition("Remount after unmount cleanup case", false);
            e.printStackTrace();
        }
    }

    /** Creates a small VFS file so that the calling thread opens a connection. */
    private static void writeSmallFile(String path)
    {
        try
        {
            File f = new File(path);
            f.createNewFile();
            RandomAccessFile raf = new RandomAccessFile(f, "rw");
            try
            {
                raf.write(new byte[64 * 1024]);
            }
            finally
            {
                raf.close();
            }
        }
        catch (Exception e)
        {
            IOCipherUnitTest.assertCondition("Cleanup test file could be written: " + path, false);
            e.printStackTrace();
        }
    }
}
