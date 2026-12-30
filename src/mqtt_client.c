#include "mqtt_client.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static size_t encode_rem_len(uint8_t *out, size_t len)
{
    size_t idx = 0U;
    do {
        uint8_t encoded = (uint8_t)(len % 128U);
        len /= 128U;
        if (len > 0U) {
            encoded |= 0x80U;
        }
        out[idx++] = encoded;
    } while (len > 0U && idx < 4U);
    return idx;
}

static size_t write_utf8_str(uint8_t *dst, const char *s)
{
    size_t slen = strlen(s);
    dst[0] = (uint8_t)(slen >> 8U);
    dst[1] = (uint8_t)(slen & 0xFFU);
    memcpy(dst + 2U, s, slen);
    return 2U + slen;
}

size_t mqtt_encode_connect(uint8_t *buf, size_t cap, const char *client_id, uint16_t keepalive_sec)
{
    if (buf == NULL || client_id == NULL) {
        return 0U;
    }
    size_t id_len = strlen(client_id);
    size_t rem_len = 10U + 2U + id_len; /* Var header (10) + client_id UTF8 string */
    if (cap < (5U + rem_len)) {
        return 0U;
    }

    size_t pos = 0U;
    buf[pos++] = 0x10U; /* CONNECT */
    pos += encode_rem_len(buf + pos, rem_len);
    pos += write_utf8_str(buf + pos, "MQTT");
    buf[pos++] = 0x04U; /* Protocol Level 4 (MQTT 3.1.1) */
    buf[pos++] = 0x02U; /* Clean Session */
    buf[pos++] = (uint8_t)(keepalive_sec >> 8U);
    buf[pos++] = (uint8_t)(keepalive_sec & 0xFFU);
    pos += write_utf8_str(buf + pos, client_id);
    return pos;
}

size_t mqtt_encode_publish_qos1(uint8_t *buf,
                                size_t cap,
                                const char *topic,
                                const uint8_t *payload,
                                size_t payload_len,
                                uint16_t pkt_id,
                                bool dup)
{
    if (buf == NULL || topic == NULL || (payload == NULL && payload_len > 0U)) {
        return 0U;
    }
    size_t tlen = strlen(topic);
    size_t rem_len = 2U + tlen + 2U + payload_len;
    if (cap < (5U + rem_len)) {
        return 0U;
    }

    size_t pos = 0U;
    buf[pos++] = (uint8_t)(0x32U | (dup ? 0x08U : 0x00U)); /* PUBLISH QoS 1 */
    pos += encode_rem_len(buf + pos, rem_len);
    pos += write_utf8_str(buf + pos, topic);
    buf[pos++] = (uint8_t)(pkt_id >> 8U);
    buf[pos++] = (uint8_t)(pkt_id & 0xFFU);
    if (payload_len > 0U) {
        memcpy(buf + pos, payload, payload_len);
        pos += payload_len;
    }
    return pos;
}

static mqtt_status_t net_send_all(int fd, const uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    size_t sent = 0U;
    while (sent < len) {
        struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int prc = poll(&pfd, 1, (int)timeout_ms);
        if (prc == 0) {
            return MQTT_ERR_TIMEOUT;
        }
        if (prc < 0) {
            if (errno == EINTR) continue;
            return MQTT_ERR_NET;
        }
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return MQTT_ERR_NET;
        }
        sent += (size_t)n;
    }
    return MQTT_OK;
}

static mqtt_status_t net_recv_exact(int fd, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    size_t got = 0U;
    while (got < len) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int prc = poll(&pfd, 1, (int)timeout_ms);
        if (prc == 0) {
            return MQTT_ERR_TIMEOUT;
        }
        if (prc < 0) {
            if (errno == EINTR) continue;
            return MQTT_ERR_NET;
        }
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            return MQTT_ERR_NET;
        }
        got += (size_t)n;
    }
    return MQTT_OK;
}

void mqtt_client_init(mqtt_client_t *cli,
                      const char *host,
                      uint16_t port,
                      const char *client_id,
                      uint16_t keepalive_sec,
                      uint32_t io_timeout_ms)
{
    memset(cli, 0, sizeof(*cli));
    cli->sock_fd = -1;
    cli->port = port;
    cli->keepalive_sec = keepalive_sec;
    cli->io_timeout_ms = (io_timeout_ms > 0U) ? io_timeout_ms : 2000U;
    cli->next_pkt_id = 1U;
    snprintf(cli->host, sizeof(cli->host), "%s", host ? host : "127.0.0.1");
    snprintf(cli->client_id, sizeof(cli->client_id), "%s", client_id ? client_id : "bbb_gw");
}

mqtt_status_t mqtt_client_connect(mqtt_client_t *cli)
{
    if (cli == NULL) {
        return MQTT_ERR_NET;
    }
    mqtt_client_disconnect(cli);

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", cli->port);

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(cli->host, port_str, &hints, &res) != 0 || res == NULL) {
        return MQTT_ERR_NET;
    }

    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(res);
        return MQTT_ERR_NET;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int crc = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if (crc < 0 && errno != EINPROGRESS) {
        close(fd);
        return MQTT_ERR_NET;
    }
    if (crc != 0) {
        struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int prc = poll(&pfd, 1, (int)cli->io_timeout_ms);
        if (prc <= 0) {
            close(fd);
            return (prc == 0) ? MQTT_ERR_TIMEOUT : MQTT_ERR_NET;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0 || so_err != 0) {
            close(fd);
            return MQTT_ERR_NET;
        }
    }

    uint8_t pkt[256];
    size_t plen = mqtt_encode_connect(pkt, sizeof(pkt), cli->client_id, cli->keepalive_sec);
    mqtt_status_t st = net_send_all(fd, pkt, plen, cli->io_timeout_ms);
    if (st != MQTT_OK) {
        close(fd);
        return st;
    }

    uint8_t connack[4];
    st = net_recv_exact(fd, connack, sizeof(connack), cli->io_timeout_ms);
    if (st != MQTT_OK) {
        close(fd);
        return st;
    }
    if (connack[0] != 0x20U || connack[1] != 0x02U || connack[3] != 0x00U) {
        close(fd);
        return MQTT_ERR_PROTO;
    }

    cli->sock_fd = fd;
    cli->connected = true;
    cli->reconnects++;
    return MQTT_OK;
}

void mqtt_client_disconnect(mqtt_client_t *cli)
{
    if (cli != NULL && cli->sock_fd >= 0) {
        close(cli->sock_fd);
        cli->sock_fd = -1;
    }
    if (cli != NULL) {
        cli->connected = false;
    }
}

mqtt_status_t mqtt_client_publish_qos1(mqtt_client_t *cli,
                                       const char *topic,
                                       const uint8_t *payload,
                                       size_t payload_len,
                                       bool dup)
{
    if (cli == NULL || !cli->connected || cli->sock_fd < 0) {
        return MQTT_ERR_NET;
    }

    uint16_t pkt_id = cli->next_pkt_id;
    uint8_t pkt[1024];
    size_t plen = mqtt_encode_publish_qos1(pkt, sizeof(pkt), topic, payload, payload_len, pkt_id, dup);
    if (plen == 0U) {
        return MQTT_ERR_PROTO;
    }

    mqtt_status_t st = net_send_all(cli->sock_fd, pkt, plen, cli->io_timeout_ms);
    if (st != MQTT_OK) {
        mqtt_client_disconnect(cli);
        return st;
    }
    cli->tx_packets++;

    uint8_t puback[4];
    st = net_recv_exact(cli->sock_fd, puback, sizeof(puback), cli->io_timeout_ms);
    if (st != MQTT_OK) {
        mqtt_client_disconnect(cli);
        return st;
    }
    uint16_t ack_id = ((uint16_t)puback[2] << 8U) | (uint16_t)puback[3];
    if (puback[0] != 0x40U || puback[1] != 0x02U || ack_id != pkt_id) {
        mqtt_client_disconnect(cli);
        return MQTT_ERR_PROTO;
    }

    cli->next_pkt_id++;
    if (cli->next_pkt_id == 0U) {
        cli->next_pkt_id = 1U;
    }
    cli->acked_packets++;
    return MQTT_OK;
}

mqtt_status_t mqtt_client_ping(mqtt_client_t *cli)
{
    if (cli == NULL || !cli->connected || cli->sock_fd < 0) {
        return MQTT_ERR_NET;
    }
    const uint8_t pingreq[2] = { 0xC0U, 0x00U };
    mqtt_status_t st = net_send_all(cli->sock_fd, pingreq, sizeof(pingreq), cli->io_timeout_ms);
    if (st != MQTT_OK) {
        mqtt_client_disconnect(cli);
        return st;
    }
    uint8_t pingresp[2];
    st = net_recv_exact(cli->sock_fd, pingresp, sizeof(pingresp), cli->io_timeout_ms);
    if (st != MQTT_OK || pingresp[0] != 0xD0U || pingresp[1] != 0x00U) {
        mqtt_client_disconnect(cli);
        return (st == MQTT_OK) ? MQTT_ERR_PROTO : st;
    }
    return MQTT_OK;
}
