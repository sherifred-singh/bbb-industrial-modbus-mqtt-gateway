#include "modbus_rtu.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/serial.h>
#endif

static speed_t map_baudrate(uint32_t baud)
{
    switch (baud) {
        case 9600U:   return B9600;
        case 19200U:  return B19200;
        case 38400U:  return B38400;
        case 57600U:  return B57600;
        case 115200U: return B115200;
        default:      return B9600;
    }
}

uint16_t modbus_crc16(const uint8_t *buf, size_t len)
{
    uint16_t crc = 0xFFFFU;
    if (buf == NULL) {
        return crc;
    }
    for (size_t i = 0U; i < len; i++) {
        crc ^= (uint16_t)buf[i];
        for (int b = 0; b < 8; b++) {
            if ((crc & 0x0001U) != 0U) {
                crc = (uint16_t)((crc >> 1U) ^ 0xA001U);
            } else {
                crc >>= 1U;
            }
        }
    }
    return crc;
}

int modbus_rtu_open(modbus_rtu_ctx_t *ctx,
                    const char *dev_path,
                    uint32_t baudrate,
                    uint32_t timeout_ms,
                    bool enable_rs485)
{
    struct termios tio;
    if (ctx == NULL || dev_path == NULL) {
        return -1;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->fd = open(dev_path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (ctx->fd < 0) {
        return -1;
    }

    if (tcgetattr(ctx->fd, &tio) != 0) {
        close(ctx->fd);
        ctx->fd = -1;
        return -1;
    }

    tio.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    tio.c_oflag &= ~OPOST;
    tio.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    tio.c_cflag &= ~(PARENB | CSTOPB | CSIZE);
    tio.c_cflag |= (CS8 | CREAD | CLOCAL);
    speed_t spd = map_baudrate(baudrate);
    cfsetispeed(&tio, spd);
    cfsetospeed(&tio, spd);
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;

    if (tcsetattr(ctx->fd, TCSANOW, &tio) != 0) {
        close(ctx->fd);
        ctx->fd = -1;
        return -1;
    }

#if defined(__linux__) && defined(TIOCSRS485)
    if (enable_rs485) {
        struct serial_rs485 rs485conf;
        memset(&rs485conf, 0, sizeof(rs485conf));
        rs485conf.flags = SER_RS485_ENABLED | SER_RS485_RTS_ON_SEND;
        rs485conf.delay_rts_before_send = 1U;
        rs485conf.delay_rts_after_send = 1U;
        if (ioctl(ctx->fd, TIOCSRS485, &rs485conf) == 0) {
            ctx->rs485_kernel_mode = true;
        }
    }
#else
    (void)enable_rs485;
#endif

    ctx->baudrate = baudrate;
    ctx->response_timeout_ms = (timeout_ms > 0U) ? timeout_ms : 200U;
    return 0;
}

void modbus_rtu_close(modbus_rtu_ctx_t *ctx)
{
    if (ctx != NULL && ctx->fd >= 0) {
        close(ctx->fd);
        ctx->fd = -1;
    }
}

static int write_all(int fd, const uint8_t *buf, size_t len)
{
    size_t sent = 0U;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                continue;
            }
            return -1;
        }
        sent += (size_t)n;
    }
    tcdrain(fd);
    return 0;
}

static int read_exact_timeout(int fd, uint8_t *buf, size_t expected, uint32_t timeout_ms)
{
    size_t got = 0U;
    struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };

    while (got < expected) {
        int prc = poll(&pfd, 1, (int)timeout_ms);
        if (prc == 0) {
            return (got == 0U) ? -2 : -3; /* -2 full timeout, -3 truncated */
        }
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        ssize_t n = read(fd, buf + got, expected - got);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -3;
        }
        got += (size_t)n;
    }
    return 0;
}

modbus_status_t modbus_rtu_read_registers(modbus_rtu_ctx_t *ctx,
                                          uint8_t slave_id,
                                          uint8_t func_code,
                                          uint16_t start_addr,
                                          uint16_t qty,
                                          uint16_t *out_regs)
{
    uint8_t req[8];
    uint8_t rx[5U + (2U * MODBUS_MAX_READ_REGS)];

    if (ctx == NULL || ctx->fd < 0 || out_regs == NULL ||
        qty == 0U || qty > MODBUS_MAX_READ_REGS ||
        (func_code != MODBUS_FC_READ_HOLDING_REGS && func_code != MODBUS_FC_READ_INPUT_REGS)) {
        return MODBUS_ERR_IO;
    }

    req[0] = slave_id;
    req[1] = func_code;
    req[2] = (uint8_t)(start_addr >> 8U);
    req[3] = (uint8_t)(start_addr & 0xFFU);
    req[4] = (uint8_t)(qty >> 8U);
    req[5] = (uint8_t)(qty & 0xFFU);
    uint16_t crc = modbus_crc16(req, 6U);
    req[6] = (uint8_t)(crc & 0xFFU);
    req[7] = (uint8_t)(crc >> 8U);

    tcflush(ctx->fd, TCIFLUSH);
    if (write_all(ctx->fd, req, sizeof(req)) != 0) {
        return MODBUS_ERR_IO;
    }
    ctx->tx_frames++;

    /* Read 3-byte RTU header: slave, fc, byte_count/ex_code */
    int hdr_rc = read_exact_timeout(ctx->fd, rx, 3U, ctx->response_timeout_ms);
    if (hdr_rc == -2 || hdr_rc == -3) {
        ctx->timeouts++;
        return MODBUS_ERR_TIMEOUT;
    }
    if (hdr_rc < 0) {
        return MODBUS_ERR_IO;
    }

    if (rx[0] != slave_id) {
        return MODBUS_ERR_FRAME;
    }
    if ((rx[1] & 0x80U) != 0U) {
        /* Modbus exception frame: remaining 2 CRC bytes */
        uint8_t ex_crc[2];
        if (read_exact_timeout(ctx->fd, ex_crc, 2U, ctx->response_timeout_ms) != 0) {
            ctx->timeouts++;
            return MODBUS_ERR_TIMEOUT;
        }
        return MODBUS_ERR_EXCEPTION;
    }
    if (rx[1] != func_code || rx[2] != (uint8_t)(qty * 2U)) {
        return MODBUS_ERR_FRAME;
    }

    size_t rem = (size_t)rx[2] + 2U; /* payload bytes + 2-byte CRC */
    int pay_rc = read_exact_timeout(ctx->fd, rx + 3U, rem, ctx->response_timeout_ms);
    if (pay_rc == -2 || pay_rc == -3) {
        ctx->timeouts++;
        return MODBUS_ERR_TIMEOUT;
    }
    if (pay_rc < 0) {
        return MODBUS_ERR_IO;
    }

    size_t frame_len = 3U + rem;
    uint16_t rx_crc = (uint16_t)rx[frame_len - 2U] | ((uint16_t)rx[frame_len - 1U] << 8U);
    uint16_t calc_crc = modbus_crc16(rx, frame_len - 2U);
    if (rx_crc != calc_crc) {
        ctx->crc_errors++;
        return MODBUS_ERR_CRC;
    }

    for (uint16_t i = 0U; i < qty; i++) {
        size_t off = 3U + (2U * (size_t)i);
        out_regs[i] = ((uint16_t)rx[off] << 8U) | (uint16_t)rx[off + 1U];
    }
    ctx->rx_ok_frames++;
    return MODBUS_OK;
}
