#ifndef RING_QUEUE_H
#define RING_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>
#include "gateway_config.h"

typedef struct {
    telemetry_sample_t items[GATEWAY_RING_CAPACITY];
    size_t head;
    size_t tail;
    size_t count;
    uint64_t overflow_drops;
    bool shutdown;
    pthread_mutex_t mutex;
    pthread_cond_t not_empty;
} ring_queue_t;

/** Initialize queue synchronization primitives and indices. */
int ring_queue_init(ring_queue_t *q);

/** Destroy queue synchronization primitives. */
void ring_queue_destroy(ring_queue_t *q);

/** Non-blocking push from producer thread; increments overflow_drops if full. */
bool ring_queue_push(ring_queue_t *q, const telemetry_sample_t *item);

/** Pop up to max_items, blocking up to timeout_ms if empty. Returns item count popped. */
size_t ring_queue_pop_batch(ring_queue_t *q,
                            telemetry_sample_t *out_items,
                            size_t max_items,
                            uint32_t timeout_ms);

/** Signal waiting consumers to exit cleanly. */
void ring_queue_request_shutdown(ring_queue_t *q);

#endif /* RING_QUEUE_H */
