# SPDX-License-Identifier: GPL-3.0-or-later
#
# Host (Linux) build of the platform-independent code, for tests.
#   make -C tests          build and run the unit tests
#   make -C tests smbcheck build the SMB integration checkers (smbcheck, workercheck, renamecheck)

TOP      := ..
BUILD    := $(TOP)/build/host
SMB2     := $(TOP)/third_party/libsmb2
CC       ?= cc
CFLAGS   := -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter \
            -fsanitize=address,undefined -I$(SMB2)/include
LDFLAGS  := -fsanitize=address,undefined
SMB2_CFLAGS := -std=gnu11 -O2 -g -w -include stddef.h -DHAVE_CONFIG_H -D_GNU_SOURCE \
            '-D_U_=__attribute__((unused))' -I$(SMB2)/config/host \
            -I$(SMB2)/include -I$(SMB2)/include/smb2 -I$(SMB2)/lib

CORE_SRC := $(wildcard $(TOP)/source/core/*.c) $(wildcard $(TOP)/source/vfs/*.c) \
            $(wildcard $(TOP)/source/model/*.c) $(wildcard $(TOP)/source/engine/*.c) \
            $(wildcard $(TOP)/source/net/*.c) \
            $(TOP)/third_party/cjson/cJSON.c
CORE_OBJ := $(patsubst $(TOP)/%.c,$(BUILD)/%.o,$(CORE_SRC))
SMB2_SRC := $(wildcard $(SMB2)/lib/*.c)
SMB2_OBJ := $(patsubst $(TOP)/%.c,$(BUILD)/%.o,$(SMB2_SRC))

.PHONY: all check smbcheck clean
all: check

$(BUILD)/third_party/libsmb2/%.o: $(TOP)/third_party/libsmb2/%.c
	@mkdir -p $(dir $@)
	$(CC) $(SMB2_CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(TOP)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -c $< -o $@

$(BUILD)/libsmb2.a: $(SMB2_OBJ)
	ar rcs $@ $^

$(BUILD)/test_unit: $(BUILD)/tests/test_unit.o $(BUILD)/tests/fakegame.o $(BUILD)/tests/test_sync.o $(BUILD)/tests/test_ftpd.o $(BUILD)/tests/test_compat.o $(BUILD)/tests/test_flow.o $(CORE_OBJ) $(BUILD)/libsmb2.a
	$(CC) $(LDFLAGS) $^ -o $@ -lpthread

$(BUILD)/smbcheck: $(BUILD)/tools/smbcheck.o $(CORE_OBJ) $(BUILD)/libsmb2.a
	$(CC) $(LDFLAGS) $^ -o $@ -lpthread

$(BUILD)/renamecheck: $(BUILD)/tools/renamecheck.o $(CORE_OBJ) $(BUILD)/libsmb2.a
	$(CC) $(LDFLAGS) $^ -o $@ -lpthread

$(BUILD)/leakcheck: $(BUILD)/tools/leakcheck.o $(CORE_OBJ) $(BUILD)/libsmb2.a
	$(CC) $(LDFLAGS) $^ -o $@ -lpthread

$(BUILD)/netdrop: $(BUILD)/tools/netdrop.o $(CORE_OBJ) $(BUILD)/libsmb2.a
	$(CC) $(LDFLAGS) $^ -o $@ -lpthread

$(BUILD)/smbls: $(BUILD)/tools/smbls.o $(CORE_OBJ) $(BUILD)/libsmb2.a
	$(CC) $(LDFLAGS) $^ -o $@ -lpthread

check: $(BUILD)/test_unit
	$(BUILD)/test_unit

$(BUILD)/workercheck: $(BUILD)/tools/workercheck.o $(BUILD)/source/app/worker.o $(BUILD)/tests/fakegame.o \
                     $(CORE_OBJ) $(BUILD)/libsmb2.a
	$(CC) $(LDFLAGS) $^ -o $@ -lpthread

smbcheck: $(BUILD)/smbcheck $(BUILD)/smbls $(BUILD)/workercheck $(BUILD)/renamecheck

clean:
	rm -rf $(BUILD)

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
