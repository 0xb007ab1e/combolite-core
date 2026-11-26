/* Coverage ratchet for src/cdb_crdt.c (#18).
 *
 * Test-only increment: pins the remaining NULL-guard, error, edge, and decoder
 * fail-closed branches of the pure CRDT functions toward 100% C line coverage.
 * Zero src/ behaviour change. Every target is a pure function over in-memory
 * structs / byte buffers, so this TU needs no DB/pager/faultenv fixture.
 *
 * Hygiene (AC14/AC16): every local is initialised at its declaration, every
 * pointer is guarded before deref, and NULL / out-of-range / negative paths pass
 * NULL or an out-of-range value then ASSERT the typed status that comes back
 * (never a crash, hang, or garbage result). Decode fixtures are built with the
 * library's own big-endian codecs so they are endian-correct and self-checking,
 * then mutated for the reject paths.
 */
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "combolite/cdb_crdt.h"
#include "cdb_db.h"       /* pulled in by the internal header */
#include "cdb_crdt.h"     /* cdb_crdt_ts_point + cdb_crdt_ts_same_point */
#include "cdb_endian.h"   /* cdb_store_* for hand-crafted reject frames */
#include "cdb_journal.h"  /* CDB_OP_INSERT / CDB_OP_UNLINK for delta bounds */

void setUp(void) {}
void tearDown(void) {}

/* Builds an HLC with the given physical component (logical/peer fixed). */
static cdb_hlc hlc_at(uint64_t physical, uint32_t logical)
{
    cdb_hlc h;
    memset(&h, 0, sizeof h);
    h.physical = physical;
    h.logical = logical;
    h.peer_id = 1u;
    return h;
}

/* ---------------------------------------------------------------- AC1: HLC */

static void test_ratchet_hlc_edges(void)
{
    cdb_hlc clock_local;
    cdb_hlc remote;

    /* NULL guards: must return without dereferencing. */
    cdb_hlc_tick(NULL, 5u);
    memset(&remote, 0, sizeof remote);
    cdb_hlc_update(NULL, remote, 5u);

    /* cdb_hlc_compare: pin every ordering arm (physical, then logical, then
     * peer_id, then equal) so the tie-break ladder is fully covered. */
    TEST_ASSERT_EQUAL_INT(-1, cdb_hlc_compare(hlc_at(1u, 0u), hlc_at(2u, 0u)));
    TEST_ASSERT_EQUAL_INT(1, cdb_hlc_compare(hlc_at(2u, 0u), hlc_at(1u, 0u)));
    TEST_ASSERT_EQUAL_INT(-1, cdb_hlc_compare(hlc_at(5u, 1u), hlc_at(5u, 2u)));
    TEST_ASSERT_EQUAL_INT(1, cdb_hlc_compare(hlc_at(5u, 2u), hlc_at(5u, 1u)));
    {
        cdb_hlc lo = hlc_at(5u, 1u);
        cdb_hlc hi = hlc_at(5u, 1u);
        lo.peer_id = 1u;
        hi.peer_id = 2u;
        TEST_ASSERT_EQUAL_INT(-1, cdb_hlc_compare(lo, hi));
        TEST_ASSERT_EQUAL_INT(1, cdb_hlc_compare(hi, lo));
        TEST_ASSERT_EQUAL_INT(0, cdb_hlc_compare(lo, lo));
    }

    /* tick: wall-clock-advances arm, then the logical++ (else) arm. */
    memset(&clock_local, 0, sizeof clock_local);
    cdb_hlc_tick(&clock_local, 100u);
    TEST_ASSERT_EQUAL_UINT64(100u, clock_local.physical);
    TEST_ASSERT_EQUAL_UINT32(0u, clock_local.logical);
    cdb_hlc_tick(&clock_local, 50u); /* wall behind -> logical++ */
    TEST_ASSERT_EQUAL_UINT64(100u, clock_local.physical);
    TEST_ASSERT_EQUAL_UINT32(1u, clock_local.logical);

    /* update: both-physicals-equal arm -> logical = max(local,remote)+1. */
    clock_local = hlc_at(10u, 2u);
    remote = hlc_at(10u, 5u);
    cdb_hlc_update(&clock_local, remote, 0u);
    TEST_ASSERT_EQUAL_UINT64(10u, clock_local.physical);
    TEST_ASSERT_EQUAL_UINT32(6u, clock_local.logical);

    /* update: local-physical-dominant arm -> logical++. */
    clock_local = hlc_at(20u, 3u);
    remote = hlc_at(10u, 9u);
    cdb_hlc_update(&clock_local, remote, 5u);
    TEST_ASSERT_EQUAL_UINT64(20u, clock_local.physical);
    TEST_ASSERT_EQUAL_UINT32(4u, clock_local.logical);

    /* update: remote-physical-dominant arm -> adopt remote physical, logical+1. */
    clock_local = hlc_at(10u, 3u);
    remote = hlc_at(30u, 7u);
    cdb_hlc_update(&clock_local, remote, 5u);
    TEST_ASSERT_EQUAL_UINT64(30u, clock_local.physical);
    TEST_ASSERT_EQUAL_UINT32(8u, clock_local.logical);

    /* update: wall-clock-dominant else arm -> adopt wall, logical = 0. */
    clock_local = hlc_at(10u, 3u);
    remote = hlc_at(20u, 7u);
    cdb_hlc_update(&clock_local, remote, 50u);
    TEST_ASSERT_EQUAL_UINT64(50u, clock_local.physical);
    TEST_ASSERT_EQUAL_UINT32(0u, clock_local.logical);
}

/* ------------------------------------------------- AC2: vector_set guard/full */

static void test_ratchet_vector_set_guard_and_full(void)
{
    cdb_crdt_vector v;
    cdb_crdt_peer_entry out;
    uint32_t i = 0u;

    /* NULL guard: no-op, no deref. */
    cdb_crdt_vector_set(NULL, 1u, 1u, hlc_at(1u, 0u));

    /* Fill the vector to capacity with distinct peers. */
    memset(&v, 0, sizeof v);
    for (i = 0u; i < CDB_CRDT_MAX_PEERS; i++)
        cdb_crdt_vector_set(&v, i, (uint64_t)i + 1u, hlc_at((uint64_t)i, 0u));
    TEST_ASSERT_EQUAL_UINT32(CDB_CRDT_MAX_PEERS, v.count);

    /* Full-vector drop: the 33rd distinct peer is silently dropped. */
    cdb_crdt_vector_set(&v, 1000u, 99u, hlc_at(99u, 0u));
    TEST_ASSERT_EQUAL_UINT32(CDB_CRDT_MAX_PEERS, v.count);
    memset(&out, 0, sizeof out);
    TEST_ASSERT_EQUAL_INT(CDB_E_NOT_FOUND, cdb_crdt_vector_get(&v, 1000u, &out));

    /* Existing-peer update arm: re-set peer 0 updates in place, no growth. */
    cdb_crdt_vector_set(&v, 0u, 777u, hlc_at(5u, 0u));
    TEST_ASSERT_EQUAL_UINT32(CDB_CRDT_MAX_PEERS, v.count);
    memset(&out, 0, sizeof out);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_crdt_vector_get(&v, 0u, &out));
    TEST_ASSERT_EQUAL_UINT64(777u, out.counter);
}

/* ------------------------------------------------- AC3: vector_get NULL */

static void test_ratchet_vector_get_null(void)
{
    cdb_crdt_vector v;
    cdb_crdt_peer_entry out;

    memset(&v, 0, sizeof v);
    memset(&out, 0, sizeof out);

    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_crdt_vector_get(NULL, 0u, &out));
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_crdt_vector_get(&v, 0u, NULL));
    /* Empty vector: not-found (no match). */
    TEST_ASSERT_EQUAL_INT(CDB_E_NOT_FOUND, cdb_crdt_vector_get(&v, 42u, &out));
}

/* ------------------------------------------------- AC4: vector_compare */

static void test_ratchet_vector_compare_asymmetry(void)
{
    cdb_crdt_vector a;
    cdb_crdt_vector b;

    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);

    /* NULL guards collapse to EQUAL. */
    TEST_ASSERT_EQUAL_INT(CDB_CRDT_CMP_EQUAL, cdb_crdt_vector_compare(NULL, &b));
    TEST_ASSERT_EQUAL_INT(CDB_CRDT_CMP_EQUAL, cdb_crdt_vector_compare(&a, NULL));

    /* Empty vs empty -> EQUAL. */
    TEST_ASSERT_EQUAL_INT(CDB_CRDT_CMP_EQUAL, cdb_crdt_vector_compare(&a, &b));

    /* Peer only in a with counter > 0 -> a dominates. */
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    cdb_crdt_vector_set(&a, 1u, 5u, hlc_at(1u, 0u));
    TEST_ASSERT_EQUAL_INT(CDB_CRDT_CMP_DOMINATES, cdb_crdt_vector_compare(&a, &b));

    /* Peer only in b with counter > 0 -> a dominated. */
    TEST_ASSERT_EQUAL_INT(CDB_CRDT_CMP_DOMINATED, cdb_crdt_vector_compare(&b, &a));

    /* Shared peer, a strictly ahead -> dominates. */
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    cdb_crdt_vector_set(&a, 1u, 5u, hlc_at(1u, 0u));
    cdb_crdt_vector_set(&b, 1u, 3u, hlc_at(1u, 0u));
    TEST_ASSERT_EQUAL_INT(CDB_CRDT_CMP_DOMINATES, cdb_crdt_vector_compare(&a, &b));

    /* Shared peers diverging in both directions -> concurrent. */
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    cdb_crdt_vector_set(&a, 1u, 5u, hlc_at(1u, 0u));
    cdb_crdt_vector_set(&a, 2u, 1u, hlc_at(1u, 0u));
    cdb_crdt_vector_set(&b, 1u, 3u, hlc_at(1u, 0u));
    cdb_crdt_vector_set(&b, 2u, 9u, hlc_at(1u, 0u));
    TEST_ASSERT_EQUAL_INT(CDB_CRDT_CMP_CONCURRENT, cdb_crdt_vector_compare(&a, &b));

    /* Shared peer, identical counters -> equal. */
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    cdb_crdt_vector_set(&a, 1u, 4u, hlc_at(1u, 0u));
    cdb_crdt_vector_set(&b, 1u, 4u, hlc_at(1u, 0u));
    TEST_ASSERT_EQUAL_INT(CDB_CRDT_CMP_EQUAL, cdb_crdt_vector_compare(&a, &b));
}

/* ------------------------------------------------- AC5: vector_merge */

static void test_ratchet_vector_merge_guard_hlc_full(void)
{
    cdb_crdt_vector dest;
    cdb_crdt_vector src;
    cdb_crdt_peer_entry out;
    uint32_t i = 0u;

    memset(&dest, 0, sizeof dest);
    memset(&src, 0, sizeof src);

    /* NULL guards: no-op, no deref. */
    cdb_crdt_vector_merge(NULL, &src);
    cdb_crdt_vector_merge(&dest, NULL);

    /* Shared peer: src has greater counter AND greater HLC -> both arms update. */
    memset(&dest, 0, sizeof dest);
    memset(&src, 0, sizeof src);
    cdb_crdt_vector_set(&dest, 1u, 2u, hlc_at(10u, 0u));
    cdb_crdt_vector_set(&src, 1u, 5u, hlc_at(100u, 0u));
    cdb_crdt_vector_merge(&dest, &src);
    memset(&out, 0, sizeof out);
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_crdt_vector_get(&dest, 1u, &out));
    TEST_ASSERT_EQUAL_UINT64(5u, out.counter);
    TEST_ASSERT_EQUAL_UINT64(100u, out.hlc.physical);

    /* New peer into a non-full dest is added. */
    memset(&dest, 0, sizeof dest);
    memset(&src, 0, sizeof src);
    cdb_crdt_vector_set(&src, 7u, 3u, hlc_at(1u, 0u));
    cdb_crdt_vector_merge(&dest, &src);
    TEST_ASSERT_EQUAL_UINT32(1u, dest.count);

    /* Full-dest new-peer drop arm: dest at capacity, src adds a fresh peer. */
    memset(&dest, 0, sizeof dest);
    memset(&src, 0, sizeof src);
    for (i = 0u; i < CDB_CRDT_MAX_PEERS; i++)
        cdb_crdt_vector_set(&dest, i, (uint64_t)i + 1u, hlc_at((uint64_t)i, 0u));
    cdb_crdt_vector_set(&src, 5000u, 1u, hlc_at(1u, 0u));
    cdb_crdt_vector_merge(&dest, &src);
    TEST_ASSERT_EQUAL_UINT32(CDB_CRDT_MAX_PEERS, dest.count);
    memset(&out, 0, sizeof out);
    TEST_ASSERT_EQUAL_INT(CDB_E_NOT_FOUND, cdb_crdt_vector_get(&dest, 5000u, &out));
}

/* ------------------------------------------------- AC6: PN-counter guards */

static void test_ratchet_pn_counter_guards(void)
{
    cdb_pn_counter c;
    cdb_pn_counter a;
    cdb_pn_counter b;
    cdb_pn_counter d;

    /* init(NULL): no-op, no deref. */
    cdb_pn_counter_init(NULL);

    cdb_pn_counter_init(&c);

    /* inc/dec NULL guards and out-of-range peer index no-ops. */
    cdb_pn_counter_inc(NULL, 0u, 1u);
    cdb_pn_counter_dec(NULL, 0u, 1u);
    cdb_pn_counter_inc(&c, CDB_CRDT_MAX_PEERS, 1u); /* index == 32 -> dropped */
    cdb_pn_counter_dec(&c, CDB_CRDT_MAX_PEERS, 1u);
    TEST_ASSERT_EQUAL_INT64(0, cdb_pn_counter_val(&c));

    /* val(NULL) -> 0. */
    TEST_ASSERT_EQUAL_INT64(0, cdb_pn_counter_val(NULL));

    /* Normal arms: net of increments and decrements. */
    cdb_pn_counter_inc(&c, 0u, 100u);
    cdb_pn_counter_dec(&c, 0u, 30u);
    TEST_ASSERT_EQUAL_INT64(70, cdb_pn_counter_val(&c));

    /* merge NULL guards: no-op, no deref. */
    cdb_pn_counter_init(&a);
    cdb_pn_counter_init(&b);
    cdb_pn_counter_init(&d);
    cdb_pn_counter_merge(NULL, &a, &b);
    cdb_pn_counter_merge(&d, NULL, &b);
    cdb_pn_counter_merge(&d, &a, NULL);

    /* Normal merge: element-wise max over p[] and n[] (both ternary arms). */
    cdb_pn_counter_inc(&a, 1u, 10u); /* a.p greater */
    cdb_pn_counter_inc(&b, 1u, 4u);
    cdb_pn_counter_dec(&a, 2u, 3u);
    cdb_pn_counter_dec(&b, 2u, 8u); /* b.n greater */
    cdb_pn_counter_merge(&d, &a, &b);
    TEST_ASSERT_EQUAL_INT64(10 - 8, cdb_pn_counter_val(&d));
}

/* ------------------------------------------------- AC7: LWW merge errors */

static void test_ratchet_lww_merge_errors(void)
{
    cdb_crdt_field a[2];
    cdb_crdt_field b[2];
    cdb_crdt_field out[4];
    size_t n = 0u;
    cdb_status s = CDB_OK;

    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    memset(out, 0, sizeof out);

    a[0].field_id = 1u;
    a[0].op = CDB_CRDT_FIELD_SET;
    a[0].hlc = hlc_at(1u, 0u);
    a[1].field_id = 2u;
    a[1].op = CDB_CRDT_FIELD_SET;
    a[1].hlc = hlc_at(1u, 0u);

    /* count_out == NULL -> invalid arg. */
    s = cdb_crdt_lww_merge(a, 2u, b, 0u, out, 4u, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* First-pass cap exhaustion: 2 a-fields into a cap-1 buffer. */
    n = 999u;
    s = cdb_crdt_lww_merge(a, 2u, b, 0u, out, 1u, &n);
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);
    TEST_ASSERT_EQUAL_UINT32(0u, (uint32_t)n);

    /* Second-pass (b-only) cap exhaustion: a has fid 1 (fills cap 1), b adds
     * fid 2 which is not in a -> overflow on the second pass. */
    memset(b, 0, sizeof b);
    b[0].field_id = 7u;
    b[0].op = CDB_CRDT_FIELD_SET;
    b[0].hlc = hlc_at(1u, 0u);
    n = 999u;
    s = cdb_crdt_lww_merge(a, 1u, b, 1u, out, 1u, &n);
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);

    /* Success with the B-wins arm: shared field, b has the higher HLC. */
    memset(b, 0, sizeof b);
    b[0].field_id = 1u;
    b[0].op = CDB_CRDT_FIELD_SET;
    b[0].hlc = hlc_at(500u, 0u); /* strictly greater than a[0] */
    n = 0u;
    s = cdb_crdt_lww_merge(a, 1u, b, 1u, out, 4u, &n);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_UINT32(1u, (uint32_t)n);
    TEST_ASSERT_EQUAL_UINT64(500u, out[0].hlc.physical);

    /* Second-pass successful add: b carries a field absent from a, with room. */
    memset(b, 0, sizeof b);
    b[0].field_id = 1u; /* shared with a[0] -> a wins first pass */
    b[0].op = CDB_CRDT_FIELD_SET;
    b[0].hlc = hlc_at(1u, 0u);
    b[1].field_id = 9u; /* unique to b -> added on the second pass */
    b[1].op = CDB_CRDT_FIELD_SET;
    b[1].hlc = hlc_at(1u, 0u);
    n = 0u;
    s = cdb_crdt_lww_merge(a, 1u, b, 2u, out, 4u, &n);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_UINT32(2u, (uint32_t)n);
    TEST_ASSERT_EQUAL_UINT64(1u, out[0].field_id);
    TEST_ASSERT_EQUAL_UINT64(9u, out[1].field_id);
}

/* ------------------------------------------------- AC8: link resolve */

static void test_ratchet_link_resolve_branches(void)
{
    cdb_crdt_link_token a;
    cdb_crdt_link_token b;

    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);

    /* Both alive -> alive. */
    a.tombstoned = 0u;
    b.tombstoned = 0u;
    TEST_ASSERT_EQUAL_INT(1, cdb_crdt_link_resolve(a, b));

    /* Both tombstoned -> dead. */
    a.tombstoned = 1u;
    b.tombstoned = 1u;
    TEST_ASSERT_EQUAL_INT(0, cdb_crdt_link_resolve(a, b));

    /* a alive, b tombstoned: add-wins when add HLC >= del HLC. */
    a.tombstoned = 0u;
    a.hlc = hlc_at(10u, 0u);
    b.tombstoned = 1u;
    b.hlc = hlc_at(5u, 0u);
    TEST_ASSERT_EQUAL_INT(1, cdb_crdt_link_resolve(a, b));

    /* a alive, b tombstoned: removal wins when del HLC > add HLC. */
    a.hlc = hlc_at(5u, 0u);
    b.hlc = hlc_at(10u, 0u);
    TEST_ASSERT_EQUAL_INT(0, cdb_crdt_link_resolve(a, b));

    /* a tombstoned, b alive (else arm): add-wins when add HLC >= del HLC. */
    a.tombstoned = 1u;
    a.hlc = hlc_at(5u, 0u);
    b.tombstoned = 0u;
    b.hlc = hlc_at(10u, 0u);
    TEST_ASSERT_EQUAL_INT(1, cdb_crdt_link_resolve(a, b));

    /* a tombstoned, b alive: removal wins when del HLC > add HLC. */
    a.hlc = hlc_at(10u, 0u);
    b.hlc = hlc_at(5u, 0u);
    TEST_ASSERT_EQUAL_INT(0, cdb_crdt_link_resolve(a, b));
}

/* ------------------------------------------------- AC9: ts same-point */

static void test_ratchet_ts_same_point(void)
{
    cdb_crdt_ts_point a;
    cdb_crdt_ts_point b;

    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    a.series_id = 7u;
    a.ts = 100;
    a.peer_id = 3u;
    b = a;

    /* Identical triple -> same. */
    TEST_ASSERT_TRUE(cdb_crdt_ts_same_point(a, b));

    /* Each differing component independently -> not same. */
    b = a;
    b.series_id = 8u;
    TEST_ASSERT_FALSE(cdb_crdt_ts_same_point(a, b));

    b = a;
    b.ts = 101;
    TEST_ASSERT_FALSE(cdb_crdt_ts_same_point(a, b));

    b = a;
    b.peer_id = 4u;
    TEST_ASSERT_FALSE(cdb_crdt_ts_same_point(a, b));
}

/* ------------------------------------------------- AC10: delta validate */

static void test_ratchet_delta_validate_bounds(void)
{
    cdb_crdt_delta_rec r;
    uint8_t payload[4] = {1u, 2u, 3u, 4u};

    /* NULL -> invalid arg. */
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_crdt_delta_validate(NULL));

    /* Base op below CDB_OP_INSERT (base nibble 0) -> malformed. */
    memset(&r, 0, sizeof r);
    r.op = CDB_CRDT_OP_PACK(0u, CDB_CRDT_MERGE_LWW);
    TEST_ASSERT_EQUAL_INT(CDB_E_MALFORMED, cdb_crdt_delta_validate(&r));

    /* Base op above CDB_OP_UNLINK -> malformed. */
    memset(&r, 0, sizeof r);
    r.op = CDB_CRDT_OP_PACK((uint8_t)(CDB_OP_UNLINK + 1u), CDB_CRDT_MERGE_LWW);
    TEST_ASSERT_EQUAL_INT(CDB_E_MALFORMED, cdb_crdt_delta_validate(&r));

    /* Merge nibble above CDB_CRDT_MERGE_TS -> malformed. */
    memset(&r, 0, sizeof r);
    r.op = CDB_CRDT_OP_PACK(CDB_OP_INSERT, (uint8_t)(CDB_CRDT_MERGE_TS + 1u));
    TEST_ASSERT_EQUAL_INT(CDB_E_MALFORMED, cdb_crdt_delta_validate(&r));

    /* Oversized payload length -> malformed (CWE-190 screen). */
    memset(&r, 0, sizeof r);
    r.op = CDB_CRDT_OP_PACK(CDB_OP_INSERT, CDB_CRDT_MERGE_LWW);
    r.len = (size_t)CDB_CRDT_MAX_DELTA_LEN + 1u;
    r.data = payload;
    TEST_ASSERT_EQUAL_INT(CDB_E_MALFORMED, cdb_crdt_delta_validate(&r));

    /* Non-empty payload with NULL data -> invalid arg. */
    memset(&r, 0, sizeof r);
    r.op = CDB_CRDT_OP_PACK(CDB_OP_INSERT, CDB_CRDT_MERGE_LWW);
    r.len = 4u;
    r.data = NULL;
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, cdb_crdt_delta_validate(&r));

    /* Well-formed, empty payload -> ok. */
    memset(&r, 0, sizeof r);
    r.op = CDB_CRDT_OP_PACK(CDB_OP_INSERT, CDB_CRDT_MERGE_LWW);
    r.len = 0u;
    r.data = NULL;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_crdt_delta_validate(&r));

    /* Well-formed, non-empty payload -> ok. */
    memset(&r, 0, sizeof r);
    r.op = CDB_CRDT_OP_PACK(CDB_OP_UNLINK, CDB_CRDT_MERGE_TS);
    r.len = 4u;
    r.data = payload;
    TEST_ASSERT_EQUAL_INT(CDB_OK, cdb_crdt_delta_validate(&r));
}

/* ------------------------------------------------- AC11: durable codecs */

static void test_ratchet_durable_codec_guards(void)
{
    uint8_t hbuf[CDB_CRDT_HLC_ENC_LEN];
    uint8_t pbuf[CDB_CRDT_PN_ENC_LEN];
    cdb_hlc h;
    cdb_hlc dec;
    cdb_pn_counter c;
    cdb_pn_counter cdec;
    size_t len = 0u;
    cdb_status s = CDB_OK;

    /* hlc_encode(NULL out): no-op, no deref. */
    cdb_crdt_hlc_encode(hlc_at(1u, 2u), NULL);

    /* hlc_decode(NULL) -> zeroed HLC. */
    dec = cdb_crdt_hlc_decode(NULL);
    TEST_ASSERT_EQUAL_UINT64(0u, dec.physical);
    TEST_ASSERT_EQUAL_UINT32(0u, dec.logical);
    TEST_ASSERT_EQUAL_UINT32(0u, dec.peer_id);

    /* hlc encode/decode roundtrip. */
    h = hlc_at(0x0102030405060708ull, 0x090A0B0Cu);
    memset(hbuf, 0, sizeof hbuf);
    cdb_crdt_hlc_encode(h, hbuf);
    dec = cdb_crdt_hlc_decode(hbuf);
    TEST_ASSERT_EQUAL_UINT64(h.physical, dec.physical);
    TEST_ASSERT_EQUAL_UINT32(h.logical, dec.logical);
    TEST_ASSERT_EQUAL_UINT32(h.peer_id, dec.peer_id);

    cdb_pn_counter_init(&c);
    cdb_pn_counter_inc(&c, 0u, 42u);

    /* pn_encode guards. */
    len = 0u;
    s = cdb_crdt_pn_encode(NULL, pbuf, sizeof pbuf, &len);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_pn_encode(&c, pbuf, sizeof pbuf, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    len = 0u;
    s = cdb_crdt_pn_encode(&c, NULL, sizeof pbuf, &len); /* out NULL -> sizes, too small */
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)CDB_CRDT_PN_ENC_LEN, (uint32_t)len);
    len = 0u;
    s = cdb_crdt_pn_encode(&c, pbuf, 4u, &len); /* cap too small */
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);

    /* pn_encode success, then pn_decode guards + roundtrip. */
    len = 0u;
    memset(pbuf, 0, sizeof pbuf);
    s = cdb_crdt_pn_encode(&c, pbuf, sizeof pbuf, &len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)CDB_CRDT_PN_ENC_LEN, (uint32_t)len);

    s = cdb_crdt_pn_decode(NULL, len, &cdec);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_pn_decode(pbuf, len, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_pn_decode(pbuf, 4u, &cdec); /* wrong length */
    TEST_ASSERT_EQUAL_INT(CDB_E_MALFORMED, s);

    cdb_pn_counter_init(&cdec);
    s = cdb_crdt_pn_decode(pbuf, len, &cdec);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_INT64(cdb_pn_counter_val(&c), cdb_pn_counter_val(&cdec));
}

/* ------------------------------------------------- AC12: handshake codec */

static void test_ratchet_handshake_guards_bounds(void)
{
    cdb_crdt_vector v;
    cdb_crdt_vector vdec;
    uint8_t buf[256];
    uint8_t frame[20];
    uint32_t pid = 0u;
    size_t len = 0u;
    cdb_status s = CDB_OK;

    memset(&v, 0, sizeof v);
    cdb_crdt_vector_set(&v, 1u, 10u, hlc_at(3u, 1u));
    cdb_crdt_vector_set(&v, 2u, 20u, hlc_at(4u, 2u));

    /* encode guards. */
    len = 0u;
    s = cdb_crdt_handshake_encode(9u, NULL, buf, sizeof buf, &len);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_handshake_encode(9u, &v, NULL, sizeof buf, &len);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_handshake_encode(9u, &v, buf, sizeof buf, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* encode cap too small: reports needed size, fails closed. */
    len = 0u;
    s = cdb_crdt_handshake_encode(9u, &v, buf, 4u, &len);
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);
    TEST_ASSERT_TRUE(len > 0u);

    /* encode success. */
    len = 0u;
    memset(buf, 0, sizeof buf);
    s = cdb_crdt_handshake_encode(9u, &v, buf, sizeof buf, &len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);

    /* decode guards. */
    memset(&vdec, 0, sizeof vdec);
    s = cdb_crdt_handshake_decode(NULL, len, &pid, &vdec);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_handshake_decode(buf, len, NULL, &vdec);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_handshake_decode(buf, len, &pid, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* len < 10 -> truncated. */
    s = cdb_crdt_handshake_decode(buf, 9u, &pid, &vdec);
    TEST_ASSERT_EQUAL_INT(CDB_E_TRUNCATED, s);

    /* wrong magic -> malformed. */
    memset(frame, 0, sizeof frame);
    cdb_store_u32(frame, CDB_CRDT_WIRE_MAGIC ^ 0xFFu, CDB_ORDER_BIG);
    cdb_store_u16(frame + 8, 0u, CDB_ORDER_BIG);
    s = cdb_crdt_handshake_decode(frame, sizeof frame, &pid, &vdec);
    TEST_ASSERT_EQUAL_INT(CDB_E_MALFORMED, s);

    /* count > CDB_CRDT_MAX_PEERS -> overflow (CWE-190). */
    memset(frame, 0, sizeof frame);
    cdb_store_u32(frame, CDB_CRDT_WIRE_MAGIC, CDB_ORDER_BIG);
    cdb_store_u32(frame + 4, 7u, CDB_ORDER_BIG);
    cdb_store_u16(frame + 8, (uint16_t)(CDB_CRDT_MAX_PEERS + 1u), CDB_ORDER_BIG);
    s = cdb_crdt_handshake_decode(frame, sizeof frame, &pid, &vdec);
    TEST_ASSERT_EQUAL_INT(CDB_E_OVERFLOW, s);

    /* count claims a peer but body is too short -> truncated (CWE-125 screen). */
    memset(frame, 0, sizeof frame);
    cdb_store_u32(frame, CDB_CRDT_WIRE_MAGIC, CDB_ORDER_BIG);
    cdb_store_u32(frame + 4, 7u, CDB_ORDER_BIG);
    cdb_store_u16(frame + 8, 1u, CDB_ORDER_BIG); /* needs 10 + 28 = 38 bytes */
    s = cdb_crdt_handshake_decode(frame, sizeof frame, &pid, &vdec);
    TEST_ASSERT_EQUAL_INT(CDB_E_TRUNCATED, s);

    /* decode success roundtrips the vector. */
    memset(&vdec, 0, sizeof vdec);
    pid = 0u;
    s = cdb_crdt_handshake_decode(buf, len, &pid, &vdec);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_UINT32(9u, pid);
    TEST_ASSERT_EQUAL_UINT32(v.count, vdec.count);
    TEST_ASSERT_EQUAL_UINT64(10u, vdec.peers[0].counter);
    TEST_ASSERT_EQUAL_UINT64(20u, vdec.peers[1].counter);
}

/* ------------------------------------------------- AC13: slice codec */

/* Builds a canonical 2-record slice frame via the library codec. Returns the
 * encoded length through *out_len; the caller owns buf. */
static void build_slice_frame(uint8_t *buf, size_t cap, size_t *out_len)
{
    cdb_crdt_delta_rec recs[2];
    uint8_t payload[2] = {0xABu, 0xCDu};
    cdb_status s = CDB_OK;

    memset(recs, 0, sizeof recs);
    recs[0].store_id = 11u;
    recs[0].entry_id = 22u;
    recs[0].op = (uint8_t)CDB_OP_INSERT;
    recs[0].hlc = hlc_at(5u, 1u);
    recs[0].data = payload;
    recs[0].len = sizeof payload;
    recs[1].store_id = 33u;
    recs[1].entry_id = 44u;
    recs[1].op = (uint8_t)CDB_OP_UNLINK;
    recs[1].hlc = hlc_at(6u, 2u);
    recs[1].data = NULL;
    recs[1].len = 0u;

    *out_len = 0u;
    s = cdb_crdt_slice_encode(99u, recs, 2u, buf, cap, out_len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
}

static void test_ratchet_slice_guards_bounds(void)
{
    cdb_crdt_delta_rec recs[2];
    cdb_crdt_delta_rec out[2];
    uint8_t buf[256];
    uint8_t payload[2] = {0xABu, 0xCDu};
    uint32_t sender = 0u;
    size_t len = 0u;
    size_t count = 0u;
    cdb_status s = CDB_OK;

    memset(recs, 0, sizeof recs);

    /* encode: len == NULL -> invalid arg. */
    s = cdb_crdt_slice_encode(1u, recs, 1u, buf, sizeof buf, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* encode: count > 0 with NULL recs -> invalid arg. */
    len = 0u;
    s = cdb_crdt_slice_encode(1u, NULL, 1u, buf, sizeof buf, &len);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* encode: zero records is clean (header only). */
    len = 0u;
    s = cdb_crdt_slice_encode(1u, NULL, 0u, buf, sizeof buf, &len);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_UINT32(12u, (uint32_t)len);

    /* encode: buf NULL -> sizes then buffer-too-small. */
    recs[0].op = (uint8_t)CDB_OP_INSERT;
    recs[0].hlc = hlc_at(1u, 0u);
    recs[0].data = payload;
    recs[0].len = sizeof payload;
    len = 0u;
    s = cdb_crdt_slice_encode(1u, recs, 1u, NULL, sizeof buf, &len);
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);
    TEST_ASSERT_TRUE(len > 12u);

    /* Build a canonical frame for the decode paths. */
    len = 0u;
    memset(buf, 0, sizeof buf);
    build_slice_frame(buf, sizeof buf, &len);

    /* decode guards. */
    s = cdb_crdt_slice_decode(NULL, len, &sender, out, 2u, &count);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_slice_decode(buf, len, NULL, out, 2u, &count);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);
    s = cdb_crdt_slice_decode(buf, len, &sender, out, 2u, NULL);
    TEST_ASSERT_EQUAL_INT(CDB_E_INVALID_ARG, s);

    /* len < 12 -> truncated. */
    s = cdb_crdt_slice_decode(buf, 11u, &sender, out, 2u, &count);
    TEST_ASSERT_EQUAL_INT(CDB_E_TRUNCATED, s);

    /* wrong magic -> malformed. */
    {
        uint8_t bad[12];
        memset(bad, 0, sizeof bad);
        cdb_store_u32(bad, CDB_CRDT_WIRE_MAGIC ^ 0xFFu, CDB_ORDER_BIG);
        count = 0u;
        s = cdb_crdt_slice_decode(bad, sizeof bad, &sender, out, 2u, &count);
        TEST_ASSERT_EQUAL_INT(CDB_E_MALFORMED, s);
    }

    /* Size-probe: recs == NULL && cap < nrecs -> buffer-too-small, count set. */
    count = 0u;
    sender = 0u;
    s = cdb_crdt_slice_decode(buf, len, &sender, NULL, 0u, &count);
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);
    TEST_ASSERT_EQUAL_UINT32(2u, (uint32_t)count);
    TEST_ASSERT_EQUAL_UINT32(99u, sender);

    /* off + 37 > len -> truncated: header claims a record the body lacks. */
    {
        uint8_t hdr[12];
        memset(hdr, 0, sizeof hdr);
        cdb_store_u32(hdr, CDB_CRDT_WIRE_MAGIC, CDB_ORDER_BIG);
        cdb_store_u32(hdr + 4, 1u, CDB_ORDER_BIG);
        cdb_store_u32(hdr + 8, 1u, CDB_ORDER_BIG); /* nrecs = 1, no record bytes */
        count = 0u;
        s = cdb_crdt_slice_decode(hdr, sizeof hdr, &sender, out, 1u, &count);
        TEST_ASSERT_EQUAL_INT(CDB_E_TRUNCATED, s);
    }

    /* off + 37 + dlen > len -> truncated: a single record whose declared payload
     * overruns the frame (header fits, but off + 37 + dlen exceeds len). */
    {
        cdb_crdt_delta_rec one[1];
        uint8_t onebuf[128];
        size_t onelen = 0u;

        memset(one, 0, sizeof one);
        one[0].store_id = 1u;
        one[0].entry_id = 2u;
        one[0].op = (uint8_t)CDB_OP_INSERT;
        one[0].hlc = hlc_at(1u, 0u);
        one[0].data = payload;
        one[0].len = sizeof payload; /* frame = 12 + 37 + 2 = 51 */
        memset(onebuf, 0, sizeof onebuf);
        s = cdb_crdt_slice_encode(1u, one, 1u, onebuf, sizeof onebuf, &onelen);
        TEST_ASSERT_EQUAL_INT(CDB_OK, s);
        /* Chop one byte so off(12)+37=49 <= 50 but +dlen(2) = 51 > 50. */
        count = 0u;
        s = cdb_crdt_slice_decode(onebuf, onelen - 1u, &sender, out, 2u, &count);
        TEST_ASSERT_EQUAL_INT(CDB_E_TRUNCATED, s);
    }

    /* Record-beyond-cap skip arm: cap 1 over a 2-record frame decodes the first
     * record, skips the second without OOB, and fails closed buffer-too-small. */
    memset(out, 0, sizeof out);
    count = 0u;
    sender = 0u;
    s = cdb_crdt_slice_decode(buf, len, &sender, out, 1u, &count);
    TEST_ASSERT_EQUAL_INT(CDB_E_BUFFER_TOO_SMALL, s);
    TEST_ASSERT_EQUAL_UINT32(2u, (uint32_t)count);
    TEST_ASSERT_EQUAL_UINT64(11u, out[0].store_id);
    TEST_ASSERT_EQUAL_UINT64(22u, out[0].entry_id);

    /* Full success: cap >= nrecs decodes every record and roundtrips payload. */
    memset(out, 0, sizeof out);
    count = 0u;
    sender = 0u;
    s = cdb_crdt_slice_decode(buf, len, &sender, out, 2u, &count);
    TEST_ASSERT_EQUAL_INT(CDB_OK, s);
    TEST_ASSERT_EQUAL_UINT32(99u, sender);
    TEST_ASSERT_EQUAL_UINT32(2u, (uint32_t)count);
    TEST_ASSERT_EQUAL_UINT64(11u, out[0].store_id);
    TEST_ASSERT_EQUAL_UINT32(2u, (uint32_t)out[0].len);
    TEST_ASSERT_NOT_NULL(out[0].data);
    if (out[0].data != NULL) {
        TEST_ASSERT_EQUAL_UINT8(0xABu, out[0].data[0]);
        TEST_ASSERT_EQUAL_UINT8(0xCDu, out[0].data[1]);
    }
    TEST_ASSERT_EQUAL_UINT64(33u, out[1].store_id);
    TEST_ASSERT_EQUAL_UINT32(0u, (uint32_t)out[1].len);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_ratchet_hlc_edges);
    RUN_TEST(test_ratchet_vector_set_guard_and_full);
    RUN_TEST(test_ratchet_vector_get_null);
    RUN_TEST(test_ratchet_vector_compare_asymmetry);
    RUN_TEST(test_ratchet_vector_merge_guard_hlc_full);
    RUN_TEST(test_ratchet_pn_counter_guards);
    RUN_TEST(test_ratchet_lww_merge_errors);
    RUN_TEST(test_ratchet_link_resolve_branches);
    RUN_TEST(test_ratchet_ts_same_point);
    RUN_TEST(test_ratchet_delta_validate_bounds);
    RUN_TEST(test_ratchet_durable_codec_guards);
    RUN_TEST(test_ratchet_handshake_guards_bounds);
    RUN_TEST(test_ratchet_slice_guards_bounds);
    return UNITY_END();
}
