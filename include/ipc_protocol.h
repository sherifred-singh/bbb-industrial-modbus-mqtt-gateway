#ifndef IPC_PROTOCOL_H
#define IPC_PROTOCOL_H

#include <stdint.h>

#define IPC_MAGIC_V1      0x42424731U /* "BBG1" */
#define IPC_CMD_GET_STATS 1U
#define IPC_CMD_WAKEUP    2U

typedef struct {
    uint32_t magic;
    uint32_t cmd;
} ipc_request_t;

typedef struct {
    uint32_t magic;
    uint64_t poll_ok;
    uint64_t crc_errors;
    uint64_t serial_timeouts;
    uint64_t queue_drops;
    uint64_t db_inserted;
    uint64_t db_pending;
    uint64_t db_total;
    uint64_t db_evicted_acked;
    uint64_t db_evicted_unacked;
} gateway_collector_stats_t;

/** Send one-way wakeup datagram on AF_UNIX socket (non-blocking best effort). */
int ipc_send_wakeup(const char *sock_path);

/** Bind non-blocking AF_UNIX SOCK_DGRAM socket for receiving wakeup notifications. */
int ipc_open_dgram_server(const char *sock_path);

/** Create AF_UNIX SOCK_STREAM server for CLI diagnostics. */
int ipc_open_stream_server(const char *sock_path);

/** Query collector stats via AF_UNIX stream socket. Returns 0 on success. */
int ipc_query_stats(const char *sock_path, gateway_collector_stats_t *out_stats);

#endif /* IPC_PROTOCOL_H */
