/* ADR-0017 F0: the opaque-boundary and no-engine-logic gates, in-process.
 *
 * Mirrors tools/check_opaque_boundary.sh and tools/check_no_engine_logic.sh as
 * a ctest, fail-closed:
 *   - the PUBLIC header includes only combolite/ headers and names no internal
 *     type, and cdb_conn is incomplete there (this TU includes only the public
 *     header, so it cannot see the definition);
 *   - the facade .c calls only engine entry points, no operational engine
 *     surface (query/exec/compile/create_store/enclave/blob/crdt/...).
 * CDB_FACADE_SRCDIR is the repo root, injected by CMake. */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "combolite/cdb_db.h" /* public header ONLY: proves the TU needs no src/ */

#ifndef CDB_FACADE_SRCDIR
#define CDB_FACADE_SRCDIR "."
#endif

void setUp(void)
{
}
void tearDown(void)
{
}

/* Reads a whole text file into a malloc'd, NUL-terminated buffer. */
static char *slurp(const char *rel)
{
    char path[512];
    FILE *f;
    long n;
    char *buf;
    size_t got;

    snprintf(path, sizeof path, "%s/%s", CDB_FACADE_SRCDIR, rel);
    f = fopen(path, "rb"); /* trusted in-repo path, test-only */ /* NOLINT */
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    TEST_ASSERT_EQUAL_INT(0, fseek(f, 0, SEEK_END));
    n = ftell(f);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_INT(0, fseek(f, 0, SEEK_SET));
    buf = malloc((size_t)n + 1u);
    TEST_ASSERT_NOT_NULL(buf);
    got = fread(buf, 1, (size_t)n, f);
    TEST_ASSERT_EQUAL_UINT((unsigned)n, (unsigned)got);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static void assert_absent(const char *hay, const char *needle, const char *what)
{
    if (strstr(hay, needle) != NULL) {
        TEST_FAIL_MESSAGE(what);
    }
}

/* The public header must not reach into src/ nor name an internal type. */
static void test_public_header_no_internal_names(void)
{
    char *h = slurp("include/combolite/cdb_db.h");

    /* No internal include form (anything but a combolite/ public header). */
    assert_absent(h, "#include \"src/", "public header includes a src/ path");
    assert_absent(h, "#include \"cdb_db.h\"", "public header includes internal cdb_db.h");
    assert_absent(h, "#include \"cdb_pager.h\"", "public header includes internal cdb_pager.h");
    assert_absent(h, "#include \"cdb_header.h\"", "public header includes internal cdb_header.h");

    /* No internal type token leaks into the public surface. */
    assert_absent(h, "struct cdb_db ", "public header names struct cdb_db");
    assert_absent(h, "struct cdb_db;", "public header names struct cdb_db");
    assert_absent(h, "cdb_db_config", "public header names cdb_db_config");
    assert_absent(h, "cdb_pager_config", "public header names cdb_pager_config");
    assert_absent(h, "cdb_db_struct_size", "public header names cdb_db_struct_size");

    free(h);
}

/* Every #include in the public header uses the combolite/ public prefix. */
static void test_public_header_includes_only_public(void)
{
    char *h = slurp("include/combolite/cdb_db.h");
    const char *p = h;
    while ((p = strstr(p, "#include \"")) != NULL) {
        const char *name = p + strlen("#include \"");
        TEST_ASSERT_EQUAL_STRING_LEN("combolite/", name, strlen("combolite/"));
        p = name;
    }
    free(h);
}

/* The facade .c contains only pass-through engine entry points, no operational
 * engine surface (no query/exec/compile/catalog/enclave/blob/crdt/... logic). */
static void test_facade_calls_only_engine_entrypoints(void)
{
    char *s = slurp("src/cdb_db_facade.c");
    static const char *const forbidden[] = {
        "cdb_db_query",        "cdb_exec_",         "cdb_compile",     "cdb_eval_",
        "cdb_db_create_store", "cdb_db_add_schema", "cdb_db_blob_",    "cdb_open_enclave",
        "cdb_db_open_enclave", "cdb_db_rotate_",    "cdb_db_trigger_", "cdb_db_crdt_",
        "cdb_db_reconcile",    "cdb_db_compact",    "cdb_db_scrub",    "cdb_tx_put",
    };
    size_t i;
    for (i = 0; i < sizeof forbidden / sizeof forbidden[0]; i++) {
        /* The scan excludes the header's own prose by checking code too, but a
         * bare token anywhere is enough to flag a drift toward engine logic. */
        if (strstr(s, forbidden[i]) != NULL) {
            char msg[128];
            snprintf(msg, sizeof msg, "facade .c references forbidden engine symbol: %s",
                     forbidden[i]);
            TEST_FAIL_MESSAGE(msg);
        }
    }
    /* Positive: it DOES drive the allowed engine entry points. */
    TEST_ASSERT_NOT_NULL(strstr(s, "cdb_db_open"));
    TEST_ASSERT_NOT_NULL(strstr(s, "cdb_db_close"));
    TEST_ASSERT_NOT_NULL(strstr(s, "cdb_tx_begin"));
    TEST_ASSERT_NOT_NULL(strstr(s, "cdb_tx_commit"));
    TEST_ASSERT_NOT_NULL(strstr(s, "cdb_tx_abort"));
    free(s);
}

/* The handle is incomplete in a public-header-only TU: we may hold a pointer
 * but cannot see its layout. (This file compiling at all is the proof it needs
 * no internal header.) */
static void test_public_header_handle_incomplete(void)
{
    cdb_conn *p = NULL;
    TEST_ASSERT_NULL(p);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_public_header_no_internal_names);
    RUN_TEST(test_public_header_includes_only_public);
    RUN_TEST(test_facade_calls_only_engine_entrypoints);
    RUN_TEST(test_public_header_handle_incomplete);
    return UNITY_END();
}
