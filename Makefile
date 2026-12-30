CC ?= gcc
CFLAGS ?= -std=gnu11 -Wall -Wextra -Werror -O2 -pthread -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L
INCLUDES = -Iinclude -Ithird_party/sqlite
LDFLAGS ?= -pthread -ldl -lm

BUILD_DIR = build
BIN_DIR = bin

SQLITE_SRC = third_party/sqlite/sqlite3.c
SQLITE_OBJ = $(BUILD_DIR)/sqlite3.o

CORE_SRCS = src/ring_queue.c src/modbus_rtu.c src/storage_wal.c src/mqtt_client.c src/ipc_protocol.c
CORE_OBJS = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(CORE_SRCS))

BINS = $(BIN_DIR)/gateway_collector $(BIN_DIR)/gateway_uploader $(BIN_DIR)/gatewayctl
TESTS = $(BIN_DIR)/test_modbus_pty $(BIN_DIR)/test_storage_wal $(BIN_DIR)/test_mqtt_broker $(BIN_DIR)/test_fault_e2e

.PHONY: all clean dirs tests

all: dirs $(BINS)

dirs:
	@mkdir -p $(BUILD_DIR) $(BIN_DIR)

$(SQLITE_OBJ): $(SQLITE_SRC)
	$(CC) -O2 -pthread -DSQLITE_THREADSAFE=1 -DSQLITE_DEFAULT_WAL_SYNCHRONOUS=2 -w -c $< -o $@

$(BUILD_DIR)/%.o: src/%.c
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

$(BIN_DIR)/gateway_collector: $(BUILD_DIR)/gateway_collector.o $(CORE_OBJS) $(SQLITE_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/gateway_uploader: $(BUILD_DIR)/gateway_uploader.o $(CORE_OBJS) $(SQLITE_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/gatewayctl: $(BUILD_DIR)/gatewayctl.o $(CORE_OBJS) $(SQLITE_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_modbus_pty: tests/test_modbus_pty.c $(CORE_OBJS) $(SQLITE_OBJ)
	$(CC) $(CFLAGS) $(INCLUDES) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_storage_wal: tests/test_storage_wal.c $(CORE_OBJS) $(SQLITE_OBJ)
	$(CC) $(CFLAGS) $(INCLUDES) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_mqtt_broker: tests/test_mqtt_broker.c $(CORE_OBJS) $(SQLITE_OBJ)
	$(CC) $(CFLAGS) $(INCLUDES) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/test_fault_e2e: tests/test_fault_e2e.c $(CORE_OBJS) $(SQLITE_OBJ)
	$(CC) $(CFLAGS) $(INCLUDES) $^ -o $@ $(LDFLAGS)

tests: dirs $(TESTS)
	./$(BIN_DIR)/test_modbus_pty
	./$(BIN_DIR)/test_storage_wal
	./$(BIN_DIR)/test_mqtt_broker
	./$(BIN_DIR)/test_fault_e2e

clean:
	rm -rf $(BUILD_DIR) $(BIN_DIR)
