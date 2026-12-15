/* ADR-0017 F0: fail-closed + RAII behaviour of the facade.
 *
 * NULL args -> CDB_E_INVALID_ARG; a forced open failure frees everything and
 * leaves no half-built handle (ASan proves no leak); double-close is guarded
 * via the null-the-handle idiom; transaction status passes through unchanged;
 * out-of-range config is rejected. Public-header-only. ASan+UBSan clean. */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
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
    snprintf(dir, sizeof dir, "%s/facade_fc_%ld", CDB_TEST_TMPDIR, (long)getpid());
    TEST_ASSERT_EQUAL_INT(CDB_OK, env.ops->mkdir(env.ctx, dir));
    snprintf(base, sizeof base, "%s/db", dir);
}

void tearDown(void)
{
    char path[240];
    snprintf(path, sizeof path, "%s.cdbarch", base);
    (void)env.ops->remove(env.ctx, path);
    (void)env.ops->rmdir(env.ctx, dir);
}

static void test_null_args_rejected(void)
{
    cdb_conn *c = (cdb_conn *)0x1; /* sentinel: open must overwrite to NULL */
    cdb_conn_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;

    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_open(NULL, &env, base, &cfg));

    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_open(&c, NULL, base, &cfg));
    TEST_ASSERT_NULL(c);
    c = (cdb_conn *)0x1;
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_open(&c, &env, NULL, &cfg));
    TEST_ASSERT_NULL(c);

    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_close(NULL));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_tx_begin(NULL, CDB_CONN_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_tx_commit(NULL));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_tx_abort(NULL));
}

static void test_bad_config_rejected(void)
{
    cdb_conn *c = (cdb_conn *)0x1;
    cdb_conn_config cfg;

    /* page_log2 below the engine's floor. */
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;
    cfg.page_log2 = 3;
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);

    /* page_log2 above the ceiling. */
    c = (cdb_conn *)0x1;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;
    cfg.page_log2 = 20;
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);

    /* An oversized record payload is capped (DoS bound), fail-closed. */
    c = (cdb_conn *)0x1;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;
    cfg.max_record_bytes = (size_t)1u << 30;
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);

    /* An unknown durability on the open config is rejected. */
    c = (cdb_conn *)0x1;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;
    cfg.durability = (cdb_conn_durability)99;
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);

    /* An over-large open-store cap is rejected (DoS bound). */
    c = (cdb_conn *)0x1;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;
    cfg.max_open_stores = 1000000u;
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);
}

static void test_null_config_defaults(void)
{
    cdb_conn *c = (cdb_conn *)0x1;
    /* cfg == NULL means all-defaults (create == 0): an absent archive is
     * CDB_E_NOT_FOUND, with *out left NULL and no leak. */
    TEST_ASSERT_EQUAL_INT(CDB_E_NOT_FOUND, cdb_conn_open(&c, &env, base, NULL));
    TEST_ASSERT_NULL(c);
}

static void test_off_durability_roundtrips(void)
{
    cdb_conn *c = NULL;
    cdb_conn_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;
    cfg.durability = CDB_CONN_DURABILITY_OFF;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_begin(c, CDB_CONN_DURABILITY_OFF));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_commit(c));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_close(c));
}

static void test_allocation_failure_fail_closed(void)
{
    cdb_conn *c;
    cdb_conn_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;

    /* Forced handle-malloc failure (test lever): typed error, no handle. */
    TEST_ASSERT_EQUAL_INT(0, setenv("CDB_FACADE_HANDLE_FAIL", "1", 1));
    c = (cdb_conn *)0x1;
    TEST_ASSERT_EQUAL_INT(CDB_E_OUT_OF_BUDGET, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);
    TEST_ASSERT_EQUAL_INT(0, unsetenv("CDB_FACADE_HANDLE_FAIL"));

    /* Forced buffer-allocation failure at the first and a later index: the
     * facade frees everything already allocated and reports a typed error with
     * no half-built handle (ASan proves no leak on these partial-open paths). */
    TEST_ASSERT_EQUAL_INT(0, setenv("CDB_FACADE_ALLOC_FAIL", "0", 1));
    c = (cdb_conn *)0x1;
    TEST_ASSERT_EQUAL_INT(CDB_E_OUT_OF_BUDGET, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);
    TEST_ASSERT_EQUAL_INT(0, unsetenv("CDB_FACADE_ALLOC_FAIL"));

    TEST_ASSERT_EQUAL_INT(0, setenv("CDB_FACADE_ALLOC_FAIL", "6", 1));
    c = (cdb_conn *)0x1;
    TEST_ASSERT_EQUAL_INT(CDB_E_OUT_OF_BUDGET, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);
    TEST_ASSERT_EQUAL_INT(0, unsetenv("CDB_FACADE_ALLOC_FAIL"));
}

static void test_open_failure_no_leak_no_partial_handle(void)
{
    cdb_conn *c = (cdb_conn *)0x1;
    cdb_conn_config cfg;
    /* create == 0 on an absent archive: the facade mallocs its buffers, the
     * engine reports CDB_E_NOT_FOUND, and the facade must free everything and
     * leave *out NULL (ASan verifies no leak on this path). */
    memset(&cfg, 0, sizeof cfg);
    TEST_ASSERT_EQUAL_INT(CDB_E_NOT_FOUND, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_NULL(c);
}

static void test_double_close_guarded(void)
{
    cdb_conn *c = NULL;
    cdb_conn_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_open(&c, &env, base, &cfg));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_close(c));
    c = NULL; /* null-the-handle idiom: a second close on NULL is a safe no-op */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_close(c));
}

static void test_tx_status_passthrough(void)
{
    cdb_conn *c = NULL;
    cdb_conn_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.create = 1;

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_open(&c, &env, base, &cfg));

    /* commit/abort with no transaction open: engine CDB_E_STATE passes through. */
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, cdb_conn_tx_commit(c));
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, cdb_conn_tx_abort(c));

    /* begin twice: the second is CDB_E_STATE (one transaction at a time). */
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_begin(c, CDB_CONN_DURABILITY_DEFAULT));
    TEST_ASSERT_EQUAL_INT(CDB_E_STATE, cdb_conn_tx_begin(c, CDB_CONN_DURABILITY_DEFAULT));

    /* an unknown durability is caught before reaching the engine. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_conn_tx_begin(c, (cdb_conn_durability)42));

    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_tx_abort(c));
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_conn_close(c));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_null_args_rejected);
    RUN_TEST(test_bad_config_rejected);
    RUN_TEST(test_null_config_defaults);
    RUN_TEST(test_off_durability_roundtrips);
    RUN_TEST(test_open_failure_no_leak_no_partial_handle);
    RUN_TEST(test_allocation_failure_fail_closed);
    RUN_TEST(test_double_close_guarded);
    RUN_TEST(test_tx_status_passthrough);
    return UNITY_END();
}
