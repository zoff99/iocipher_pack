import info.guardianproject.iocipher.File;
import info.guardianproject.iocipher.VirtualFileSystem;

/**
 * Tests for the new raw-SQL JNI API: rawQuery() and execSQL().
 *
 * NOTE on ordering: the VFS caches prepared statements with the legacy
 * sqlite3_prepare (v1). Running DDL (CREATE/DROP TABLE) through execSQL
 * bumps the schema cookie, which makes the next VFS file operation on
 * this shared connection fail until the cache lazily re-prepares. So all
 * VFS file operations here are done BEFORE any DDL; after the DDL we only
 * use rawQuery/execSQL, which prepare a fresh statement on every call.
 * This suite also runs after TestCompact and before TestUnmountCleanup
 * (which remounts, giving a fresh cache) for the same reason.
 */
public class TestRawSql {
    public static void run() {
        System.out.println("\n--- Test: Raw SQL (rawQuery / execSQL) ---");
        VirtualFileSystem vfs = IOCipherUnitTest.vfs;
        try {
            // rawQuery sees the virtual filesystem's own tables.
            // Done FIRST, before any DDL (see class note on ordering).
            File f = new File("/rawsql_probe.txt");
            if (f.exists()) f.delete();
            f.createNewFile();
            String json = vfs.rawQuery("SELECT count(*) AS n FROM meta_data WHERE key = '/rawsql_probe.txt'");
            IOCipherUnitTest.assertCondition("rawQuery sees VFS metadata",
                    "[{\"n\":1}]".equals(json));
            f.delete();

            // execSQL: create a scratch table and insert a row
            vfs.execSQL("CREATE TABLE rawsql_demo (id INTEGER PRIMARY KEY, note TEXT)");
            vfs.execSQL("INSERT INTO rawsql_demo VALUES (1, 'hello')");
            json = vfs.rawQuery("SELECT * FROM rawsql_demo");
            IOCipherUnitTest.assertCondition("rawQuery returns exact JSON rows",
                    "[{\"id\":1,\"note\":\"hello\"}]".equals(json));

            // empty result set
            json = vfs.rawQuery("SELECT * FROM rawsql_demo WHERE id = 999");
            IOCipherUnitTest.assertCondition("empty result is []", "[]".equals(json));

            // column types: integer, float, NULL, text
            json = vfs.rawQuery("SELECT 42 AS i, 2.5 AS f, NULL AS n, 'x' AS t");
            IOCipherUnitTest.assertCondition("types render as JSON",
                    "[{\"i\":42,\"f\":2.500000,\"n\":null,\"t\":\"x\"}]".equals(json));

            // double quote and backslash must be JSON-escaped
            json = vfs.rawQuery("SELECT 'a\"b\\c' AS s");
            IOCipherUnitTest.assertCondition("quotes and backslashes are escaped",
                    "[{\"s\":\"a\\\"b\\\\c\"}]".equals(json));

            // control characters become \n etc.
            json = vfs.rawQuery("SELECT 'a' || char(10) || 'b' AS s");
            IOCipherUnitTest.assertCondition("newline is escaped",
                    "[{\"s\":\"a\\nb\"}]".equals(json));

            // bad SQL throws IllegalArgumentException
            boolean threw = false;
            try { vfs.execSQL("THIS IS NOT SQL"); }
            catch (IllegalArgumentException e) { threw = true; }
            IOCipherUnitTest.assertCondition("execSQL bad SQL throws IllegalArgumentException", threw);

            threw = false;
            try { vfs.rawQuery("THIS IS NOT SQL"); }
            catch (IllegalArgumentException e) { threw = true; }
            IOCipherUnitTest.assertCondition("rawQuery bad SQL throws IllegalArgumentException", threw);

            // null SQL throws NullPointerException
            threw = false;
            try { vfs.rawQuery(null); }
            catch (NullPointerException e) { threw = true; }
            IOCipherUnitTest.assertCondition("rawQuery(null) throws NullPointerException", threw);

            threw = false;
            try { vfs.execSQL(null); }
            catch (NullPointerException e) { threw = true; }
            IOCipherUnitTest.assertCondition("execSQL(null) throws NullPointerException", threw);

            // execSQL joins an open transaction
            vfs.beginTransaction();
            vfs.execSQL("INSERT INTO rawsql_demo VALUES (2, 'tx')");
            vfs.completeTransaction();
            json = vfs.rawQuery("SELECT count(*) AS n FROM rawsql_demo");
            IOCipherUnitTest.assertCondition("execSQL joins open transaction",
                    "[{\"n\":2}]".equals(json));

            // many rows + LIMIT
            vfs.beginTransaction();
            for (int i = 3; i <= 102; i++) {
                vfs.execSQL("INSERT INTO rawsql_demo VALUES (" + i + ", 'row')");
            }
            vfs.completeTransaction();
            json = vfs.rawQuery("SELECT id FROM rawsql_demo ORDER BY id LIMIT 3");
            IOCipherUnitTest.assertCondition("LIMIT works on big results",
                    "[{\"id\":1},{\"id\":2},{\"id\":3}]".equals(json));

            // cleanup
            vfs.execSQL("DROP TABLE rawsql_demo");
        } catch (Exception e) {
            IOCipherUnitTest.assertCondition("Raw SQL test failed with exception", false);
            e.printStackTrace();
        }
    }
}
