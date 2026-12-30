#include "ring_queue.h"
#include <errno.h>
#include <string.h>
#include <time.h>

int ring_queue_init(ring_queue_t *q)
{
    pthread_condattr_t attr;
    if (q == NULL) {
        return -1;
    }
    memset(q, 0, sizeof(*q));

    if (pthread_mutex_init(&q->mutex, NULL) != 0) {
        return -1;
    }
    if (pthread_condattr_init(&attr) != 0) {
        pthread_mutex_destroy(&q->mutex);
        return -1;
    }
    /* Monotonic clock prevents NTP wall-clock adjustments from distorting timed waits */
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (pthread_cond_init(&q->not_empty, &attr) != 0) {
        pthread_condattr_destroy(&attr);
        pthread_mutex_destroy(&q->mutex);
        return -1;
    }
    pthread_condattr_destroy(&attr);
    return 0;
}

void ring_queue_destroy(ring_queue_t *q)
{
    if (q == NULL) {
        return;
    }
    pthread_cond_destroy(&q->not_empty);
    pthread_mutex_destroy(&q->mutex);
}

bool ring_queue_push(ring_queue_t *q, const telemetry_sample_t *item)
{
    if (q == NULL || item == NULL) {
        return false;
    }
    pthread_mutex_lock(&q->mutex);
    if (q->count >= GATEWAY_RING_CAPACITY) {
        q->overflow_drops++;
        pthread_mutex_unlock(&q->mutex);
        return false;
    }
    q->items[q->head] = *item;
    q->head = (q->head + 1U) % GATEWAY_RING_CAPACITY;
    q->count++;
    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->mutex);
    return true;
}

size_t ring_queue_pop_batch(ring_queue_t *q,
                            telemetry_sample_t *out_items,
                            size_t max_items,
                            uint32_t timeout_ms)
{
    if (q == NULL || out_items == NULL || max_items == 0U) {
        return 0U;
    }

    pthread_mutex_lock(&q->mutex);
    if (q->count == 0U && !q->shutdown && timeout_ms > 0U) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        ts.tv_sec += (time_t)(timeout_ms / 1000U);
        ts.tv_nsec += (long)((timeout_ms % 1000U) * 1000000UL);
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        while (q->count == 0U && !q->shutdown) {
            int rc = pthread_cond_timedwait(&q->not_empty, &q->mutex, &ts);
            if (rc == ETIMEDOUT) {
                break;
            }
        }
    }

    size_t popped = 0U;
    while (popped < max_items && q->count > 0U) {
        out_items[popped++] = q->items[q->tail];
        q->tail = (q->tail + 1U) % GATEWAY_RING_CAPACITY;
        q->count--;
    }
    pthread_mutex_unlock(&q->mutex);
    return popped;
}

void ring_queue_request_shutdown(ring_queue_t *q)
{
    if (q == NULL) {
        return;
    }
    pthread_mutex_lock(&q->mutex);
    q->shutdown = true;
    pthread_cond_broadcast(&q->not_empty);
    pthread_mutex_unlock(&q->mutex);
}
