#ifndef MODBUS_RTU_H
#define MODBUS_RTU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MODBUS_FC_READ_HOLDING_REGS  0x03U
#define MODBUS_FC_READ_INPUT_REGS    0x04U
#define MODBUS_MAX_READ_REGS         32U

typedef enum {
    MODBUS_OK            = 0,
    MODBUS_ERR_IO        = -1,
    MODBUS_ERR_TIMEOUT   = -2,
    MODBUS_ERR_CRC       = -3,
    MODBUS_ERR_FRAME     = -4,
    MODBUS_ERR_EXCEPTION = -5
} modbus_status_t;

typedef struct {
    int      fd;
    uint32_t baudrate;
    uint32_t response_timeout_ms;
    bool     rs485_kernel_mode;
    uint64_t tx_frames;
    uint64_t rx_ok_frames;
    uint64_t crc_errors;
    uint64_t timeouts;
} modbus_rtu_ctx_t;

/** Compute standard Modbus RTU CRC-16 (polynomial 0xA001, LSB first on wire). */
uint16_t modbus_crc16(const uint8_t *buf, size_t len);

/** Open and configure serial port (8N1 raw mode + optional TIOCSRS485). */
int modbus_rtu_open(modbus_rtu_ctx_t *ctx,
                    const char *dev_path,
                    uint32_t baudrate,
                    uint32_t timeout_ms,
                    bool enable_rs485);

/** Close serial port descriptor safely. */
void modbus_rtu_close(modbus_rtu_ctx_t *ctx);

/** Read `qty` 16-bit registers using FC03 or FC04 with timeout and CRC checks. */
modbus_status_t modbus_rtu_read_registers(modbus_rtu_ctx_t *ctx,
                                          uint8_t slave_id,
                                          uint8_t func_code,
                                          uint16_t start_addr,
                                          uint16_t qty,
                                          uint16_t *out_regs);

#endif /* MODBUS_RTU_H */
