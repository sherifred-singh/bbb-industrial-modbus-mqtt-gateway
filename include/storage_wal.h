#ifndef STORAGE_WAL_H
#define STORAGE_WAL_H

#include <stddef.h>
#include <stdint.h>
#include "gateway_config.h"

struct sqlite3;

typedef struct {
    struct sqlite3 *db;
    uint64_t max_rows;
    uint64_t inserted_total;
    uint64_t evicted_acked_total;
    uint64_t evicted_unacked_total;
} storage_ctx_t;

/** Open (or create) SQLite database in WAL + FULL synchronous mode and initialize schema. */
int storage_open(storage_ctx_t *ctx, const char *db_path, uint64_t max_rows);

/** Close database connection cleanly. */
void storage_close(storage_ctx_t *ctx);

/** Transactionally insert batch, enforcing bounded max_rows quota beforehand. */
int storage_insert_batch(storage_ctx_t *ctx,
                         const telemetry_sample_t *samples,
                         size_t count);

/** Fetch up to max_count oldest unacknowledged (acked=0) rows ordered by id ASC. */
int storage_fetch_unacked(storage_ctx_t *ctx,
                          telemetry_sample_t *out_samples,
                          size_t max_count,
                          size_t *out_count);

/** Transactionally mark given database row IDs as acknowledged (acked=1). */
int storage_mark_acked(storage_ctx_t *ctx, const int64_t *db_ids, size_t count);

/** Query current unacked and total row counts. */
int storage_get_counts(storage_ctx_t *ctx, uint64_t *out_pending, uint64_t *out_total);

#endif /* STORAGE_WAL_H */
