#ifndef MQTT_CLIENT_H
#define MQTT_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    MQTT_OK          = 0,
    MQTT_ERR_NET     = -1,
    MQTT_ERR_TIMEOUT = -2,
    MQTT_ERR_PROTO   = -3
} mqtt_status_t;

typedef struct {
    int      sock_fd;
    char     host[128];
    uint16_t port;
    char     client_id[64];
    uint16_t keepalive_sec;
    uint16_t next_pkt_id;
    uint32_t io_timeout_ms;
    bool     connected;
    uint64_t tx_packets;
    uint64_t acked_packets;
    uint64_t reconnects;
} mqtt_client_t;

/** Initialize MQTT client state structure (does not connect yet). */
void mqtt_client_init(mqtt_client_t *cli,
                      const char *host,
                      uint16_t port,
                      const char *client_id,
                      uint16_t keepalive_sec,
                      uint32_t io_timeout_ms);

/** Connect TCP socket to broker and complete MQTT v3.1.1 CONNECT/CONNACK handshake. */
mqtt_status_t mqtt_client_connect(mqtt_client_t *cli);

/** Close TCP socket safely. */
void mqtt_client_disconnect(mqtt_client_t *cli);

/** Publish payload on topic with QoS 1 and wait for matching PUBACK. */
mqtt_status_t mqtt_client_publish_qos1(mqtt_client_t *cli,
                                       const char *topic,
                                       const uint8_t *payload,
                                       size_t payload_len,
                                       bool dup);

/** Send PINGREQ and wait for PINGRESP to maintain keepalive session. */
mqtt_status_t mqtt_client_ping(mqtt_client_t *cli);

/** Encode raw MQTT CONNECT packet (exposed for unit testing). Returns packet byte length. */
size_t mqtt_encode_connect(uint8_t *buf, size_t cap, const char *client_id, uint16_t keepalive_sec);

/** Encode raw MQTT QoS 1 PUBLISH packet (exposed for unit testing). Returns packet byte length. */
size_t mqtt_encode_publish_qos1(uint8_t *buf,
                                size_t cap,
                                const char *topic,
                                const uint8_t *payload,
                                size_t payload_len,
                                uint16_t pkt_id,
                                bool dup);

#endif /* MQTT_CLIENT_H */
