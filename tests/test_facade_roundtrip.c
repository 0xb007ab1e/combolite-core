/* ADR-0017 F0: public facade round-trip over the real host environment.
 *
 * open -> tx_begin(commit) -> tx_begin(abort) -> close -> reopen -> close, all
 * CDB_OK. Built against ONLY the public header. Run twice by ctest: once plain
 * (must pass) and once with CDB_FACADE_CHAOS=1 (the red->green lever makes the
 * first open return a typed error, so this binary fails and WILL_FAIL passes).
 * ASan+UBSan clean. */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "unity.h"

#include "combolite/cdb_db.h"
#include "combolite/cdb_env.h"

#ifndef CDB_TEST_TMPDIR
#define CDB_TEST_TMPDIR "."
#endif

static cdb_hostenv he;
static cdb_env env;
static char dir[192];
static char base[220];

void setUp(void)
{
    cdb_hostenv_init(&he, &env);
    snprintf(dir, sizeof dir, "%s/facade_rt_%ld", CDB_TEST_TMPDIR, (long)getpid());
    /* mkdir on an existing directory is not an error (cdb_env contract). */
    TEST_ASSERT_EQUAL_INT(CDB_OK, env.ops->mkdir(env.ctx, dir));
    snprintf(base, sizeof base, "%s/db", dir);
}

void tearDown(void)
{
    char path[240];
    /* Best-effort cleanup; ignore status so a failed test still tidies up. */
    snprintf(path, sizeof path, "%s.cdbarch", base);
    (void)env.ops->remove(env.ctx, path);
    (void)env.ops->rmdir(env.ctx, dir);
}

static void test_open_tx_commit_abort_close_reopen(void)
{
    cdb_conn *c = NULL;
    cdb_conn_config cfg;

    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NOT_NULL(c);

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_begin(c, CDB_CONN_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_commit(c));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_begin(c, CDB_CONN_DURABILITY_FULL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_abort(c));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_close(c));
    c = NULL;

    /* Reopen the now-at-rest archive (no create needed). */
    memset(&cfg, 0, sizeof cfg);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_begin(c, CDB_CONN_DURABILITY_NORMAL));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_commit(c));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_close(c));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_open_tx_commit_abort_close_reopen);
    return UNITY_END();
}
