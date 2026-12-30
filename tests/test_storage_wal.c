#include "storage_wal.h"
#include <assert.h>
#include <stdio.h>
#include <unistd.h>

static void cleanup_db_files(const char *path)
{
    char tmp[256];
    unlink(path);
    snprintf(tmp, sizeof(tmp), "%s-wal", path);
    unlink(tmp);
    snprintf(tmp, sizeof(tmp), "%s-shm", path);
    unlink(tmp);
}

int main(void)
{
    printf("=== Test Suite: SQLite WAL Offline Persistence & Quota ===\n");
    const char *db_path = "/tmp/test_bbb_gateway.db";
    cleanup_db_files(db_path);

    storage_ctx_t store;
    assert(storage_open(&store, db_path, 50U) == 0);

    /* 1. Insert 40 records and verify pending count */
    telemetry_sample_t batch[40];
    for (uint32_t i = 0U; i < 40U; i++) {
        batch[i] = (telemetry_sample_t){
            .seq_no = i + 1U,
            .ts_utc_ms = 1700000000000LL + (int64_t)i,
            .slave_id = 1U,
            .reg_addr = 0x0010U,
            .raw_value = (uint16_t)(100U + i),
            .quality = TELEM_QUALITY_OK
        };
    }
    assert(storage_insert_batch(&store, batch, 40U) == 0);

    uint64_t pending = 0U, total = 0U;
    assert(storage_get_counts(&store, &pending, &total) == 0);
    assert(pending == 40U && total == 40U);

    /* 2. Acknowledge oldest 25 rows */
    telemetry_sample_t fetched[30];
    size_t got = 0U;
    assert(storage_fetch_unacked(&store, fetched, 25U, &got) == 0 && got == 25U);
    int64_t ack_ids[25];
    for (size_t i = 0U; i < 25U; i++) {
        ack_ids[i] = fetched[i].db_id;
    }
    assert(storage_mark_acked(&store, ack_ids, 25U) == 0);
    assert(storage_get_counts(&store, &pending, &total) == 0);
    assert(pending == 15U && total == 40U);
    printf("[PASS] Transactional WAL insert and selective PUBACK commit\n");

    /* 3. Storage-full quota enforcement: push 40 more into 50-row cap
     * Needs 30 slots -> must evict 25 acked + 5 oldest unacked rows */
    for (uint32_t i = 0U; i < 40U; i++) {
        batch[i].seq_no = 100U + i;
    }
    assert(storage_insert_batch(&store, batch, 40U) == 0);
    assert(storage_get_counts(&store, &pending, &total) == 0);
    assert(total == 50U && pending == 50U);
    assert(store.evicted_acked_total == 25U);
    assert(store.evicted_unacked_total == 5U);

    /* Reopen DB to prove durability across process restart */
    storage_close(&store);
    assert(storage_open(&store, db_path, 50U) == 0);
    assert(storage_fetch_unacked(&store, fetched, 1U, &got) == 0 && got == 1U);
    assert(fetched[0].seq_no == 31U); /* Oldest 5 unacked (26..30) were evicted FIFO */
    printf("[PASS] Bounded storage quota evicted acked first, then oldest unacked FIFO\n");

    storage_close(&store);
    cleanup_db_files(db_path);
    return 0;
}
