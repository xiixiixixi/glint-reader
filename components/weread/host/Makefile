# 微信读书协议核心的主机构建：单元测试与命令行工具，不进固件。
# Host build for the WeRead protocol core: unit tests and the CLI. Not part of the firmware.
#
# make test   编译并运行单元测试 / build and run unit tests
# make cli    编译 weread_cli（需要系统 libcurl）/ build weread_cli (needs system libcurl)

CC ?= cc
CFLAGS ?= -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter
CJSON_DIR ?= ../../../managed_components/espressif__cjson/cJSON
INCLUDES := -I../include -I$(CJSON_DIR)
CORE := ../wr_crypto.c ../wr_proto.c ../wr_text.c ../wr_parse.c ../wr_mem.c $(CJSON_DIR)/cJSON.c
FLOW := ../weread_client.c ../wr_store.c
BUILD := build

.PHONY: all test cli clean

all: test

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/test_core: test_core.c $(FLOW) $(CORE) test_vectors.h | $(BUILD)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_core.c $(FLOW) $(CORE)

# 测试实际界面计时函数，只替换硬件和后台请求。/ Test the real UI clock with hardware and worker requests stubbed.
$(BUILD)/reader_tick.inc: ../weread_worker.c Makefile | $(BUILD)
	awk '/^#define WR_(RT_CHUNK|TICK_CLAMP_MS|PERSIST_MS|READER_LOOKUP_MS|CLOUD_REFRESH_MS|STANDBY_WAIT_MS|STANDBY_UPLOAD_GRACE_MS|STANDBY_LOGIN_GRACE_MS) / { print } \
	     /^(static bool pending_work|static const wr_pending_t\* reader_pending_slot|static bool reader_upload_due|void weread_reader_(tick|close)|void weread_(wait_upload|resume_standby)|static bool prepare_standby|bool weread_prepare_(standby|reader_lock)|bool weread_poll_reader_lock)\(/ { body=1 } \
	     body { print } /^}/ { body=0 }' $< > $@

$(BUILD)/test_reader_tick: test_reader_tick.c $(BUILD)/reader_tick.inc | $(BUILD)
	$(CC) $(CFLAGS) $(INCLUDES) -I$(BUILD) -o $@ $<

test: $(BUILD)/test_core $(BUILD)/test_reader_tick
	$(BUILD)/test_core
	$(BUILD)/test_reader_tick

cli: $(BUILD)/weread_cli

QRCODE_DIR ?= ../../../managed_components/espressif__qrcode
SDKROOT ?= $(shell xcrun --show-sdk-path 2>/dev/null)
CLI_FLAGS := $(CFLAGS) $(INCLUDES) -I$(QRCODE_DIR) -DWR_DUMP -isysroot $(SDKROOT)
CLI_SOURCES := weread_cli.c $(FLOW) $(CORE) $(QRCODE_DIR)/qrcodegen.c

$(BUILD)/weread_cli: $(CLI_SOURCES) | $(BUILD)
	$(CC) $(CLI_FLAGS) -o $@ $(CLI_SOURCES) -lcurl

clean:
	rm -rf $(BUILD)

# 带地址擦洗的测试，用来抓内存错误。/ Tests under AddressSanitizer to catch memory errors.
.PHONY: test-asan
test-asan: | $(BUILD)
	$(CC) -std=gnu11 -O1 -g -fsanitize=address -fno-omit-frame-pointer -Wno-deprecated-declarations $(INCLUDES) \
	    -o $(BUILD)/test_asan test_core.c $(FLOW) $(CORE)
	$(BUILD)/test_asan
