#include "mqtt_client.h"
#include <arpa/inet.h>
#include <assert.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    int listen_fd;
    uint16_t port;
    volatile int stop;
    volatile int drop_next_puback;
    volatile uint64_t rx_publishes;
    volatile uint64_t rx_dup_publishes;
} mock_broker_t;

static void *broker_thread(void *arg)
{
    mock_broker_t *b = (mock_broker_t *)arg;
    uint8_t buf[1024];

    while (!b->stop) {
        struct pollfd lpfd = { .fd = b->listen_fd, .events = POLLIN, .revents = 0 };
        if (poll(&lpfd, 1, 20) <= 0) {
            continue;
        }
        int cfd = accept(b->listen_fd, NULL, NULL);
        if (cfd < 0) {
            continue;
        }

        while (!b->stop) {
            struct pollfd cpfd = { .fd = cfd, .events = POLLIN, .revents = 0 };
            if (poll(&cpfd, 1, 20) <= 0) {
                continue;
            }
            ssize_t n = recv(cfd, buf, sizeof(buf), 0);
            if (n <= 0) {
                break;
            }
            uint8_t pkt_type = buf[0] & 0xF0U;
            if (pkt_type == 0x10U) { /* CONNECT */
                const uint8_t connack[4] = { 0x20U, 0x02U, 0x00U, 0x00U };
                send(cfd, connack, 4U, MSG_NOSIGNAL);
            } else if (pkt_type == 0x30U) { /* PUBLISH QoS 1 */
                b->rx_publishes++;
                if ((buf[0] & 0x08U) != 0U) {
                    b->rx_dup_publishes++;
                }
                /* Decode varint remaining length (assume <128 for test) */
                uint16_t tlen = ((uint16_t)buf[2] << 8U) | (uint16_t)buf[3];
                size_t pid_off = 4U + (size_t)tlen;
                if (b->drop_next_puback) {
                    b->drop_next_puback = 0;
                    break; /* Simulate abrupt network disconnect mid-flight */
                }
                uint8_t puback[4] = { 0x40U, 0x02U, buf[pid_off], buf[pid_off + 1U] };
                send(cfd, puback, 4U, MSG_NOSIGNAL);
            } else if (pkt_type == 0xC0U) { /* PINGREQ */
                const uint8_t pingresp[2] = { 0xD0U, 0x00U };
                send(cfd, pingresp, 2U, MSG_NOSIGNAL);
            }
        }
        close(cfd);
    }
    return NULL;
}

int main(void)
{
    printf("=== Test Suite: MQTT v3.1.1 QoS 1 Client & Network Drop ===\n");

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(lfd >= 0);
    int opt = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(lfd, 4) == 0);

    socklen_t alen = sizeof(addr);
    assert(getsockname(lfd, (struct sockaddr *)&addr, &alen) == 0);

    mock_broker_t broker = {
        .listen_fd = lfd,
        .port = ntohs(addr.sin_port),
        .stop = 0,
        .drop_next_puback = 0
    };
    pthread_t tid;
    assert(pthread_create(&tid, NULL, broker_thread, &broker) == 0);

    mqtt_client_t cli;
    mqtt_client_init(&cli, "127.0.0.1", broker.port, "bbb_node_01", 30U, 300U);

    /* 1. Connect + Publish QoS 1 + Ping */
    assert(mqtt_client_connect(&cli) == MQTT_OK);
    const char *msg1 = "{\"seq\":1,\"val\":425}";
    assert(mqtt_client_publish_qos1(&cli, "factory/line1/node1", (const uint8_t *)msg1, strlen(msg1), false) == MQTT_OK);
    assert(mqtt_client_ping(&cli) == MQTT_OK);
    printf("[PASS] MQTT CONNECT, QoS 1 PUBLISH->PUBACK, and PINGREQ verified\n");

    /* 2. Drop PUBACK abruptly -> verify disconnect -> reconnect & retry with DUP=1 */
    broker.drop_next_puback = 1;
    assert(mqtt_client_publish_qos1(&cli, "factory/line1/node1", (const uint8_t *)msg1, strlen(msg1), false) != MQTT_OK);
    assert(!cli.connected);

    assert(mqtt_client_connect(&cli) == MQTT_OK);
    assert(mqtt_client_publish_qos1(&cli, "factory/line1/node1", (const uint8_t *)msg1, strlen(msg1), true) == MQTT_OK);
    assert(broker.rx_dup_publishes == 1U && cli.acked_packets == 2U);
    printf("[PASS] Network disconnect caught; reconnect & DUP=1 retry recovered cleanly\n");

    mqtt_client_disconnect(&cli);
    broker.stop = 1;
    pthread_join(tid, NULL);
    close(lfd);
    return 0;
}
