#define _XOPEN_SOURCE 600
#include "modbus_rtu.h"
#include "ring_queue.h"
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

typedef struct {
    int master_fd;
    volatile int stop;
    volatile int inject_bad_crc;
    volatile int drop_reply;
} pty_slave_t;

static void configure_raw(int fd)
{
    struct termios tio;
    assert(tcgetattr(fd, &tio) == 0);
    tio.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    tio.c_oflag &= ~OPOST;
    tio.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    assert(tcsetattr(fd, TCSANOW, &tio) == 0);
}

static void *pty_slave_thread(void *arg)
{
    pty_slave_t *s = (pty_slave_t *)arg;
    uint8_t req[64];

    while (!s->stop) {
        struct pollfd pfd = { .fd = s->master_fd, .events = POLLIN, .revents = 0 };
        int prc = poll(&pfd, 1, 20);
        if (prc <= 0) {
            continue;
        }
        ssize_t n = read(s->master_fd, req, sizeof(req));
        if (n < 8) {
            continue;
        }
        if (s->drop_reply) {
            continue;
        }
        uint16_t req_crc = (uint16_t)req[6] | ((uint16_t)req[7] << 8U);
        if (req_crc != modbus_crc16(req, 6U)) {
            continue;
        }

        uint8_t rsp[9];
        rsp[0] = req[0];
        rsp[1] = req[1];
        rsp[2] = 4U;      /* 2 registers = 4 bytes */
        rsp[3] = 0x12U;
        rsp[4] = 0x34U;
        rsp[5] = 0xABU;
        rsp[6] = 0xCDU;
        uint16_t crc = modbus_crc16(rsp, 7U);
        if (s->inject_bad_crc) {
            crc ^= 0x00FFU;
        }
        rsp[7] = (uint8_t)(crc & 0xFFU);
        rsp[8] = (uint8_t)(crc >> 8U);
        ssize_t wn = write(s->master_fd, rsp, sizeof(rsp));
        (void)wn;
    }
    return NULL;
}

int main(void)
{
    printf("=== Test Suite: Modbus RTU PTY & Ring Queue ===\n");

    int pty_master = posix_openpt(O_RDWR | O_NOCTTY);
    assert(pty_master >= 0);
    assert(grantpt(pty_master) == 0);
    assert(unlockpt(pty_master) == 0);
    configure_raw(pty_master);

    const char *slave_name = ptsname(pty_master);
    assert(slave_name != NULL);

    pty_slave_t sim = {
        .master_fd = pty_master,
        .stop = 0,
        .inject_bad_crc = 0,
        .drop_reply = 0
    };
    pthread_t tid;
    assert(pthread_create(&tid, NULL, pty_slave_thread, &sim) == 0);

    modbus_rtu_ctx_t mb;
    assert(modbus_rtu_open(&mb, slave_name, 115200U, 120U, false) == 0);

    /* 1. Valid Modbus read */
    uint16_t regs[2] = { 0 };
    assert(modbus_rtu_read_registers(&mb, 1U, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 2U, regs) == MODBUS_OK);
    assert(regs[0] == 0x1234U && regs[1] == 0xABCDU);
    printf("[PASS] Valid Modbus RTU FC03 response over Linux PTY\n");

    /* 2. Corrupted CRC injection */
    sim.inject_bad_crc = 1;
    assert(modbus_rtu_read_registers(&mb, 1U, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 2U, regs) == MODBUS_ERR_CRC);
    assert(mb.crc_errors == 1U);
    printf("[PASS] Invalid Modbus CRC rejected cleanly\n");

    /* 3. Missing slave timeout */
    sim.inject_bad_crc = 0;
    sim.drop_reply = 1;
    assert(modbus_rtu_read_registers(&mb, 2U, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 2U, regs) == MODBUS_ERR_TIMEOUT);
    assert(mb.timeouts == 1U);
    printf("[PASS] Missing slave serial timeout handled safely\n");

    sim.stop = 1;
    pthread_join(tid, NULL);
    modbus_rtu_close(&mb);
    close(pty_master);

    /* 4. Ring queue overflow + batch drain check */
    ring_queue_t q;
    assert(ring_queue_init(&q) == 0);
    for (uint32_t i = 0U; i < GATEWAY_RING_CAPACITY + 5U; i++) {
        telemetry_sample_t s = { .seq_no = i, .raw_value = (uint16_t)i };
        bool ok = ring_queue_push(&q, &s);
        assert(ok == (i < GATEWAY_RING_CAPACITY));
    }
    assert(q.overflow_drops == 5U);
    telemetry_sample_t batch[16];
    size_t popped = ring_queue_pop_batch(&q, batch, 16U, 10U);
    assert(popped == 16U && batch[0].seq_no == 0U && batch[15].seq_no == 15U);
    ring_queue_destroy(&q);
    printf("[PASS] Ring queue overflow bounds and batch drain verified\n");

    return 0;
}
