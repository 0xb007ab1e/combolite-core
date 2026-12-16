/* Regression for F-C1: the CMBQL compiler must reject malformed/unknown statements
 * (fail closed) instead of silently consuming the token and reporting success.
 * Guards against over-correction: well-formed statements (incl. the flux forms
 * repaired for F-C1b) still compile. Spec 19. */
#include "unity.h"
#include "cdb_compiler.h"
#include <string.h>
void setUp(void){} void tearDown(void){}
static cdb_status compile(const char *src){
    uint8_t bc[4096]; size_t n=0; cdb_compile_error e; memset(&e,0,sizeof e);
    return cdb_compile_proc(src, strlen(src), NULL, bc, sizeof bc, &n, &e);
}
static const char *const bad[] = {
    "FOOBAR baz;", "@#$%^&*(", "123 456;", "notakeyword \"x\";",
    "WOBBLE 5;", "ZZZ;",
    /* F-C1c: MODEL present but missing / unknown store model must be rejected */
    "CREATE STORE \"x\" MODEL;", "CREATE STORE \"x\" MODEL notamodel;",
    /* F-C1c DDL slice: a missing REQUIRED operand must fail closed, not compile
     * to a partial/no-op program (gorovehq/combolite-core#10). */
    "CREATE STORE;", "CREATE STORE",
    "CREATE SERIES;", "CREATE SERIES \"s\";",
    "ADD SCHEMA;", "ADD SCHEMA \"store\";",
    "ADD SCHEMA(\"store\");", "ADD SCHEMA(\"store\", \"{}\";",
    /* F-C1c DML slice: required operands (#10) */
    "INSERT INTO;", "INSERT INTO \"x\";",
    "UPDATE;", "UPDATE \"x\" SET;",
    "PATCH DOC \"x\";", "REPLACE DOC \"x\" \"e\";",
    "DELETE FROM;", "DELETE FROM \"x\";",
    "update(\"t\", 5);", "delete(\"s\");",
    /* F-C1c security/RBAC slice (#10): required operands on privilege,
     * key-rotation and destructive-drop statements fail closed. */
    "GRANT;", "GRANT ROLE 1 TO;", "grant_role(1, 2, 0);",
    "CHECK PERM;", "CHECK PERM 1 SCOPE;", "check_perm(1, 0);",
    "ROTATE MASTER;", "ROTATE foo;", "ROTATE ENCLAVE 1 KEY;",
    "REGISTER PRINCIPAL 1 TENANT;", "register_principal(1, 2);",
    /* M27 (14.3.4): the enclave operands dropped -- CREATE assigns the ID and
     * OPEN resolves the key from the record, so the old two-operand forms are
     * now rejected. */
    "OPEN ENCLAVE 1 KEY \"k\";", "create_enclave(1, \"k\");", "CREATE ENCLAVE 1 KEY \"k\";",
    "CREATE ENCLAVE;", "CREATE ENCLAVE 1 KEY;", "create_enclave();", "open_enclave();",
    "DROP STORE;", "DROP TRIGGER;", "drop_store();",
    /* F-C1c timeseries/trigger/link slice (#10): required operands on TS
     * writes/retention/downsample, trigger and link definitions, and link
     * mutations fail closed. "DOWNSAMPLE SOURCE 1:1 INTO;" is the #10 repro. */
    "APPEND;", "append(\"s\");", "APPEND INTO \"s\";",
    "PRUNE;", "prune(\"s\");",
    "retention(\"s\");", "retention(\"s\", \"x\");",
    "APPLY RETENTION;",
    "DOWNSAMPLE SOURCE 1:1 INTO;", "downsample(source: [1, 1]);",
    "create_series(\"s\");", "series(\"s\");", "create_store(\"x\");",
    "CREATE TRIGGER;", "CREATE TRIGGER \"t\" ON;", "create_trigger(\"t\", \"s\");",
    "CREATE LINK TYPE;", "create_link_type(\"x\");",
    "LINK;", "link(type: 1, from: [10, 100]);",
    "unlink(1);", "REINFORCE;",
    /* F-C1c misc slice (#10 follow-up): required operands on peer/sync,
     * SET PEER / SET RETENTION, and blob create/read/free fail closed. */
    "PEER;", "peer();", "set_peer();", "SET PEER;",
    "SET RETENTION;", "SET RETENTION \"s\" SERIES \"x\" AGE;",
    "SYNC;", "sync();", "SYNC IMPORT;",
    "FREE BLOB;", "free_blob();", "free_blob(\"s\");", "FREE BLOB \"s\";",
    "create_blob();", "create_blob(\"s\");",
    "read_blob();", "read_blob(\"s\");",
    /* Completeness audit: the yield/into piped-flux sink was still fail-open.
     * (CREATE ENCLAVE kw is fixed on the RBAC slice branch / PR #128.) */
    "yield();", "yield(5) | into();",
};
static const char *const good[] = {
    "", ";",
    "CREATE STORE \"docs\" MODEL document;",
    "INSERT INTO \"docs\" (\"{\\\"n\\\":1}\", \"a\");",
    "RECLAIM;", "RECONCILE;",
    "reinforce(type: 1, from: [10, 100], to: [20, 200], weight: 1.5);",
    "link(type: 1, from: [10, 100], to: [20, 200], weight: 2.5, time: 5000);",
    "unlink(type: 1, from: [10, 100], to: [20, 200]);",
    "downsample(source: [1, 1], into: [1, 2], step: 60, from: 0, to: 1000);",
    "CREATE LINK TYPE \"authored\" CARDINALITY 1:N ENFORCED;",
    /* F-C1c characterization net: the well-formed DDL forms must still compile
     * after the required-operand tightening (no over-correction). */
    "CREATE STORE \"x\";",
    "CREATE SERIES \"s\" \"name\";",
    "ADD SCHEMA \"store\" \"{}\";",
    "ADD SCHEMA(\"store\", \"{}\");",
    "INSERT INTO \"docs\" \"{}\";",
    "INSERT INTO \"t\" VALUES (\"{}\");",
    "UPDATE \"t\" SET \"{}\" WHERE ID = 5;",
    "update(\"t\", 5, \"{}\");",
    "PATCH DOC \"s\" 5 WITH \"{}\";",
    "REPLACE DOC \"s\" 5 WITH \"{}\";",
    "DELETE FROM \"s\" WHERE ID = 5;",
    "delete(\"s\", 5);",
    "GRANT ROLE 1 TO 2 PERMS 7;", "grant_role(1, 2, 0, 7);",
    "CHECK PERM 1 SCOPE 0 PERMS 1;", "check_perm(1, 0, 1);",
    "ROTATE MASTER KEY \"uri\";", "ROTATE ENCLAVE 1 KEY \"uri\";",
    "REGISTER PRINCIPAL 1 TENANT 2 PUBKEY \"pk\";", "register_principal(1, 2, \"pk\");",
    "OPEN ENCLAVE 1;", "create_enclave(\"k\");", "open_enclave(1);",
    "CREATE ENCLAVE KEY \"k\";",
    "DROP STORE 5;", "DROP TRIGGER \"t\";", "drop_store(5);",
    "append(\"s\", \"x\", 1, 2);",
    "prune(\"s\", \"x\", 100);",
    "retention(\"s\", \"x\", 3600);",
    "CREATE TRIGGER \"t\" ON \"s\" AFTER INSERT EXECUTE \"p\";",
    "create_series(\"s\", \"x\");",
    "CREATE LINK TYPE \"a\" CARDINALITY 1:1;",
    /* COMPACT's argument is genuinely optional (defaulted) — must stay lenient. */
    "COMPACT;", "compact(5);",
    "peer(1);", "SET PEER 2;",
    "SYNC IMPORT 3;", "sync(4);",
    "SET RETENTION \"s\" SERIES \"x\" AGE 3600;",
    "free_blob(\"s\", 10);", "FREE BLOB \"s\" PAGE 10;",
    "create_blob(\"s\", \"data\");", "read_blob(\"s\", 5);",
    "yield(5) | into(\"docs\");",
    "RETURN;", "RETURN 5;",
};
static void test_malformed_rejected(void){
    size_t i; for(i=0;i<sizeof bad/sizeof bad[0];i++)
        TEST_ASSERT_NOT_EQUAL_INT_MESSAGE(CDB_OK, compile(bad[i]), bad[i]);
}
static void test_wellformed_compiles(void){
    size_t i; for(i=0;i<sizeof good/sizeof good[0];i++)
        TEST_ASSERT_EQUAL_INT_MESSAGE(CDB_OK, compile(good[i]), good[i]);
}
int main(void){UNITY_BEGIN();RUN_TEST(test_malformed_rejected);RUN_TEST(test_wellformed_compiles);return UNITY_END();}
