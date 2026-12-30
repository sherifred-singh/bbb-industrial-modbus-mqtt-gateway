#ifndef GATEWAY_CONFIG_H
#define GATEWAY_CONFIG_H

#include <stdint.h>

#define GATEWAY_RING_CAPACITY        256U
#define GATEWAY_DEFAULT_POLL_MS      500U
#define GATEWAY_DEFAULT_TIMEOUT_MS   200U
#define GATEWAY_DEFAULT_MAX_DB_ROWS  100000U
#define GATEWAY_DEFAULT_DB_PATH      "/var/lib/bbb-gateway/telemetry.db"
#define GATEWAY_DEFAULT_IPC_SOCK     "/tmp/bbb_gateway_stats.sock"
#define GATEWAY_DEFAULT_WAKE_SOCK    "/tmp/bbb_gateway_wake.sock"

typedef enum {
    TELEM_QUALITY_OK      = 0,
    TELEM_QUALITY_CRC_ERR = 1,
    TELEM_QUALITY_TIMEOUT = 2
} telemetry_quality_t;

typedef struct {
    int64_t  db_id;
    uint32_t seq_no;
    int64_t  ts_utc_ms;
    uint8_t  slave_id;
    uint16_t reg_addr;
    uint16_t raw_value;
    uint8_t  quality;
} telemetry_sample_t;

#endif /* GATEWAY_CONFIG_H */
