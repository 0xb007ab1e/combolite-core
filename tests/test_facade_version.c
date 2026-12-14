/* ADR-0017 F0: the facade ABI version contract.
 *
 * cdb_abi_version() reports the LINKED library's version so a consumer can
 * detect compile-vs-link skew; here we assert it matches the compile-time
 * CDB_ABI_VERSION_* macros this test was built against. Public-header-only. */
#include <string.h>

#include "unity.h"

#include "combolite/cdb_db.h"

void setUp(void)
{
}
void tearDown(void)
{
}

static void test_abi_version_non_empty(void)
{
    const char *v = cdb_abi_version();
    TEST_ASSERT_NOT_NULL(v);
    TEST_ASSERT_TRUE(strlen(v) > 0);
}

static void test_abi_version_matches_macros(void)
{
    char expect[32];
    const char *v = cdb_abi_version();
    snprintf(expect, sizeof expect, "%d.%d.%d", CDB_ABI_VERSION_MAJOR, CDB_ABI_VERSION_MINOR,
             CDB_ABI_VERSION_PATCH);
    TEST_ASSERT_EQUAL_STRING(expect, v);
}

static void test_abi_version_combined_macro(void)
{
    /* The combined integer is the stable compile-time comparison form. */
    TEST_ASSERT_EQUAL_INT((CDB_ABI_VERSION_MAJOR * 10000) + (CDB_ABI_VERSION_MINOR * 100)
                              + CDB_ABI_VERSION_PATCH,
                          CDB_ABI_VERSION);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_abi_version_non_empty);
    RUN_TEST(test_abi_version_matches_macros);
    RUN_TEST(test_abi_version_combined_macro);
    return UNITY_END();
}
