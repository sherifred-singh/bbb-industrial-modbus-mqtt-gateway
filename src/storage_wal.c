#include "storage_wal.h"
#include "sqlite3.h"
#include <string.h>

static int exec_sql(sqlite3 *db, const char *sql)
{
    char *errmsg = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &errmsg);
    if (errmsg != NULL) {
        sqlite3_free(errmsg);
    }
    return (rc == SQLITE_OK) ? 0 : -1;
}

static int query_single_u64(sqlite3 *db, const char *sql, uint64_t *out)
{
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        *out = (uint64_t)sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
        return 0;
    }
    sqlite3_finalize(stmt);
    return -1;
}

static int delete_oldest_by_acked(sqlite3 *db, int acked_val, uint64_t limit, uint64_t *deleted_out)
{
    const char *sql =
        "DELETE FROM telemetry WHERE id IN ("
        "SELECT id FROM telemetry WHERE acked=? ORDER BY id ASC LIMIT ?"
        ");";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, acked_val);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)limit);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        return -1;
    }
    *deleted_out = (uint64_t)sqlite3_changes(db);
    return 0;
}

int storage_open(storage_ctx_t *ctx, const char *db_path, uint64_t max_rows)
{
    if (ctx == NULL || db_path == NULL || max_rows == 0U) {
        return -1;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->max_rows = max_rows;

    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK || db == NULL) {
        if (db != NULL) {
            sqlite3_close(db);
        }
        return -1;
    }

    if (exec_sql(db, "PRAGMA busy_timeout=3000;") != 0 ||
        exec_sql(db, "PRAGMA journal_mode=WAL;") != 0 ||
        exec_sql(db, "PRAGMA synchronous=FULL;") != 0 ||
        exec_sql(db, "PRAGMA wal_autocheckpoint=100;") != 0) {
        sqlite3_close(db);
        return -1;
    }

    const char *schema =
        "CREATE TABLE IF NOT EXISTS telemetry ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "seq_no INTEGER NOT NULL,"
        "ts_utc_ms INTEGER NOT NULL,"
        "slave_id INTEGER NOT NULL,"
        "reg_addr INTEGER NOT NULL,"
        "raw_value INTEGER NOT NULL,"
        "quality INTEGER NOT NULL,"
        "acked INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_telemetry_acked ON telemetry(acked, id);";

    if (exec_sql(db, schema) != 0) {
        sqlite3_close(db);
        return -1;
    }

    ctx->db = db;
    return 0;
}

void storage_close(storage_ctx_t *ctx)
{
    if (ctx != NULL && ctx->db != NULL) {
        sqlite3_wal_checkpoint_v2(ctx->db, NULL, SQLITE_CHECKPOINT_TRUNCATE, NULL, NULL);
        sqlite3_close(ctx->db);
        ctx->db = NULL;
    }
}

int storage_insert_batch(storage_ctx_t *ctx,
                         const telemetry_sample_t *samples,
                         size_t count)
{
    if (ctx == NULL || ctx->db == NULL || samples == NULL) {
        return -1;
    }
    if (count == 0U) {
        return 0;
    }

    if (exec_sql(ctx->db, "BEGIN IMMEDIATE;") != 0) {
        return -1;
    }

    uint64_t total_now = 0U;
    if (query_single_u64(ctx->db, "SELECT COUNT(*) FROM telemetry;", &total_now) != 0) {
        exec_sql(ctx->db, "ROLLBACK;");
        return -1;
    }

    if ((total_now + (uint64_t)count) > ctx->max_rows) {
        uint64_t need_free = (total_now + (uint64_t)count) - ctx->max_rows;
        uint64_t freed = 0U;
        if (delete_oldest_by_acked(ctx->db, 1, need_free, &freed) != 0) {
            exec_sql(ctx->db, "ROLLBACK;");
            return -1;
        }
        ctx->evicted_acked_total += freed;
        if (freed < need_free) {
            uint64_t rem = need_free - freed;
            uint64_t freed_unacked = 0U;
            if (delete_oldest_by_acked(ctx->db, 0, rem, &freed_unacked) != 0) {
                exec_sql(ctx->db, "ROLLBACK;");
                return -1;
            }
            ctx->evicted_unacked_total += freed_unacked;
        }
    }

    const char *ins_sql =
        "INSERT INTO telemetry (seq_no, ts_utc_ms, slave_id, reg_addr, raw_value, quality, acked) "
        "VALUES (?, ?, ?, ?, ?, ?, 0);";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, ins_sql, -1, &stmt, NULL) != SQLITE_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return -1;
    }

    for (size_t i = 0U; i < count; i++) {
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)samples[i].seq_no);
        sqlite3_bind_int64(stmt, 2, (sqlite3_int64)samples[i].ts_utc_ms);
        sqlite3_bind_int(stmt, 3, (int)samples[i].slave_id);
        sqlite3_bind_int(stmt, 4, (int)samples[i].reg_addr);
        sqlite3_bind_int(stmt, 5, (int)samples[i].raw_value);
        sqlite3_bind_int(stmt, 6, (int)samples[i].quality);

        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            exec_sql(ctx->db, "ROLLBACK;");
            return -1;
        }
    }
    sqlite3_finalize(stmt);

    if (exec_sql(ctx->db, "COMMIT;") != 0) {
        exec_sql(ctx->db, "ROLLBACK;");
        return -1;
    }

    ctx->inserted_total += (uint64_t)count;
    return 0;
}

int storage_fetch_unacked(storage_ctx_t *ctx,
                          telemetry_sample_t *out_samples,
                          size_t max_count,
                          size_t *out_count)
{
    if (ctx == NULL || ctx->db == NULL || out_samples == NULL || out_count == NULL) {
        return -1;
    }
    *out_count = 0U;
    if (max_count == 0U) {
        return 0;
    }

    const char *sql =
        "SELECT id, seq_no, ts_utc_ms, slave_id, reg_addr, raw_value, quality "
        "FROM telemetry WHERE acked=0 ORDER BY id ASC LIMIT ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)max_count);

    size_t idx = 0U;
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && idx < max_count) {
        out_samples[idx].db_id = (int64_t)sqlite3_column_int64(stmt, 0);
        out_samples[idx].seq_no = (uint32_t)sqlite3_column_int64(stmt, 1);
        out_samples[idx].ts_utc_ms = (int64_t)sqlite3_column_int64(stmt, 2);
        out_samples[idx].slave_id = (uint8_t)sqlite3_column_int(stmt, 3);
        out_samples[idx].reg_addr = (uint16_t)sqlite3_column_int(stmt, 4);
        out_samples[idx].raw_value = (uint16_t)sqlite3_column_int(stmt, 5);
        out_samples[idx].quality = (uint8_t)sqlite3_column_int(stmt, 6);
        idx++;
    }
    sqlite3_finalize(stmt);

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        return -1;
    }
    *out_count = idx;
    return 0;
}

int storage_mark_acked(storage_ctx_t *ctx, const int64_t *db_ids, size_t count)
{
    if (ctx == NULL || ctx->db == NULL || db_ids == NULL) {
        return -1;
    }
    if (count == 0U) {
        return 0;
    }

    if (exec_sql(ctx->db, "BEGIN IMMEDIATE;") != 0) {
        return -1;
    }
    const char *sql = "UPDATE telemetry SET acked=1 WHERE id=?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return -1;
    }

    for (size_t i = 0U; i < count; i++) {
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)db_ids[i]);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            exec_sql(ctx->db, "ROLLBACK;");
            return -1;
        }
    }
    sqlite3_finalize(stmt);

    if (exec_sql(ctx->db, "COMMIT;") != 0) {
        exec_sql(ctx->db, "ROLLBACK;");
        return -1;
    }
    return 0;
}

int storage_get_counts(storage_ctx_t *ctx, uint64_t *out_pending, uint64_t *out_total)
{
    if (ctx == NULL || ctx->db == NULL) {
        return -1;
    }
    if (out_pending != NULL) {
        if (query_single_u64(ctx->db, "SELECT COUNT(*) FROM telemetry WHERE acked=0;", out_pending) != 0) {
            return -1;
        }
    }
    if (out_total != NULL) {
        if (query_single_u64(ctx->db, "SELECT COUNT(*) FROM telemetry;", out_total) != 0) {
            return -1;
        }
    }
    return 0;
}
