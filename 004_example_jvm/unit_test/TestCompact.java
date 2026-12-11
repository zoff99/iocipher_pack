import info.guardianproject.iocipher.File;
import info.guardianproject.iocipher.FileInputStream;
import info.guardianproject.iocipher.FileOutputStream;
import info.guardianproject.iocipher.VirtualFileSystem;

/**
 * Tests for the new compact() JNI API ("Compact Database", VACUUM
 * while the VFS stays mounted), mirroring DB Browser for SQLite.
 */
public class TestCompact {

    /** size of the HOST container file in bytes */
    private static long hostSize() {
        return new java.io.File(IOCipherUnitTest.dbPath).length();
    }

    /** parse "freelist_count":N out of [{"freelist_count":N}] */
    private static long freePages(VirtualFileSystem vfs) {
        String json = vfs.rawQuery("PRAGMA freelist_count");
        String key = "\"freelist_count\":";
        int i = json.indexOf(key);
        if (i < 0) return -1;
        int start = i + key.length();
        int end = start;
        while (end < json.length() && Character.isDigit(json.charAt(end))) end++;
        return Long.parseLong(json.substring(start, end));
    }

    public static void run() {
        System.out.println("\n--- Test: Compact (VACUUM while mounted) ---");
        VirtualFileSystem vfs = IOCipherUnitTest.vfs;
        try {
            // 16 x 256 KiB = 4 MiB of virtual files
            byte[] buf = new byte[256 * 1024];
            java.util.Arrays.fill(buf, (byte) 'A');
            for (int i = 0; i < 16; i++) {
                FileOutputStream fos = new FileOutputStream(new File("/compact_" + i + ".bin"));
                fos.write(buf);
                fos.close();
            }
            vfs.execSQL("PRAGMA wal_checkpoint(TRUNCATE);");

            // delete 14, keep compact_14 and compact_15
            for (int i = 0; i < 14; i++) {
                new File("/compact_" + i + ".bin").delete();
            }
            vfs.execSQL("PRAGMA wal_checkpoint(TRUNCATE);");

            long bloated = hostSize();
            IOCipherUnitTest.assertCondition("deleted pages sit in the freelist",
                    freePages(vfs) > 0);

            vfs.compact();
            IOCipherUnitTest.assertCondition("host container file shrank", hostSize() < bloated);
            IOCipherUnitTest.assertCondition("freelist empty after compact", freePages(vfs) == 0);
            IOCipherUnitTest.assertCondition("still mounted after compact", vfs.isMounted());

            // surviving files are intact
            File keep = new File("/compact_15.bin");
            IOCipherUnitTest.assertCondition("surviving file exists", keep.exists());
            IOCipherUnitTest.assertCondition("surviving file size intact", keep.length() == 256 * 1024);
            FileInputStream fis = new FileInputStream(keep);
            byte[] head = new byte[4];
            int r = fis.read(head);
            fis.close();
            IOCipherUnitTest.assertCondition("surviving content intact",
                    r == 4 && new String(head, "UTF-8").equals("AAAA"));

            String json = vfs.rawQuery("PRAGMA integrity_check");
            IOCipherUnitTest.assertCondition("integrity_check ok",
                    "[{\"integrity_check\":\"ok\"}]".equals(json));

            // compact commits this thread's pending transaction first
            vfs.beginTransaction();
            File pending = new File("/compact_pending.txt");
            pending.createNewFile();
            vfs.compact();
            IOCipherUnitTest.assertCondition("pending work committed by compact", pending.exists());
            // do NOT call completeTransaction() here: compact already committed.
            vfs.beginTransaction();
            vfs.completeTransaction();
            IOCipherUnitTest.assertCondition("transactions healthy after compact", true);
            pending.delete();

            // background churn while compact runs: a writer thread doing
            // small writes. Transient busy errors are documented behavior
            // (see compact() javadoc), so count them but require progress.
            final int[] ok = { 0 };
            final int[] transientErrors = { 0 };
            Thread churn = new Thread(new Runnable() {
                public void run() {
                    byte[] small = new byte[4096];
                    for (int i = 0; i < 400; i++) {
                        try {
                            FileOutputStream fos = new FileOutputStream(new File("/compact_churn.bin"));
                            fos.write(small);
                            fos.close();
                            ok[0]++;
                        } catch (Exception e) {
                            transientErrors[0]++;
                        }
                        try { Thread.sleep(1); } catch (InterruptedException ie) { return; }
                    }
                }
            });
            churn.start();
            Thread.sleep(100);      // let the writer get going
            vfs.compact();          // compact while the other thread writes
            churn.join();
            IOCipherUnitTest.assertCondition("writer keeps making progress during compact", ok[0] > 300);
            IOCipherUnitTest.assertCondition("VFS usable after concurrent compact",
                    new File("/compact_churn.bin").exists());

            // cleanup
            for (int i = 14; i < 16; i++) {
                new File("/compact_" + i + ".bin").delete();
            }
            new File("/compact_churn.bin").delete();
        } catch (Exception e) {
            IOCipherUnitTest.assertCondition("Compact test failed with exception", false);
            e.printStackTrace();
        }
    }
}
