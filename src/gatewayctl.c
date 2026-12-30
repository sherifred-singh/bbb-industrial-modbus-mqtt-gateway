#include "gateway_config.h"
#include "ipc_protocol.h"
#include <stdio.h>

int main(int argc, char *argv[])
{
    const char *sock = (argc > 1) ? argv[1] : GATEWAY_DEFAULT_IPC_SOCK;
    gateway_collector_stats_t st;

    if (ipc_query_stats(sock, &st) != 0) {
        fprintf(stderr, "gatewayctl: failed to query collector socket %s\n", sock);
        return 1;
    }

    printf("=== BeagleBone Edge Gateway Status ===\n");
    printf("  Modbus Polls OK   : %llu\n", (unsigned long long)st.poll_ok);
    printf("  Modbus CRC Errors : %llu\n", (unsigned long long)st.crc_errors);
    printf("  Serial Timeouts   : %llu\n", (unsigned long long)st.serial_timeouts);
    printf("  Ring Queue Drops  : %llu\n", (unsigned long long)st.queue_drops);
    printf("  DB Inserted Total : %llu\n", (unsigned long long)st.db_inserted);
    printf("  DB Pending Sync   : %llu\n", (unsigned long long)st.db_pending);
    printf("  DB Total Rows     : %llu\n", (unsigned long long)st.db_total);
    printf("  Evicted Acked     : %llu\n", (unsigned long long)st.db_evicted_acked);
    printf("  Evicted Unacked   : %llu\n", (unsigned long long)st.db_evicted_unacked);
    return 0;
}
