# SPDX-License-Identifier: GPL-3.0-or-later
#
# NS2 (Switch 2, kaiHEN + ounce-hbloader) build of NAS Game Shelf for Switch 2.
#   make          build nasgameshelf.nro (inside the devkitA64 + libounce image)
#   make clean
# The host build for the tests is in tests/Makefile.
#
# Object files keep their directory (build/ns2/<path>.o) because file names
# repeat between the sources and libsmb2 (md5.c), which the flat libnx
# template cannot handle.

.SUFFIXES:
include $(DEVKITPRO)/libounce/switch2_rules

APP_TITLE   := NAS Game Shelf for Switch 2
APP_AUTHOR  := NAS Game Shelf for Switch 2 contributors
APP_VERSION := 0.1.0
TARGET      := nasgameshelf
BUILD       := build/ns2
ICON        := $(firstword $(wildcard $(CURDIR)/icon.jpg) $(LIBNX)/default_icon.jpg)

ARCH     := $(SWITCH2_CPU) -mtp=soft -fPIE
PKGCFG   := $(PORTLIBS)/bin/aarch64-none-elf-pkg-config
PKGS     := SDL2_ttf SDL2_image sdl2
SDL_CFLAGS := $(shell $(PKGCFG) --cflags $(PKGS))
SDL_LIBS   := $(shell $(PKGCFG) --static --libs $(PKGS))

INCLUDE  := -I$(PORTLIBS_SWITCH2)/include -I$(PORTLIBS)/include -I$(LIBNX)/include \
            -Ithird_party/libsmb2/include
CFLAGS   := -std=gnu11 -g -O2 -Wall -Wextra -Wno-unused-parameter -ffunction-sections \
            $(ARCH) $(INCLUDE) $(SDL_CFLAGS) -D__SWITCH__
SMB2_CFLAGS := -std=gnu11 -g -O2 -w -ffunction-sections $(ARCH) -include stddef.h -include config.h \
            -DHAVE_CONFIG_H -D_GNU_SOURCE '-D_U_=__attribute__((unused))' \
            -Ithird_party/libsmb2/config/switch -Ithird_party/libsmb2/include \
            -Ithird_party/libsmb2/include/smb2 -Ithird_party/libsmb2/lib \
            -I$(LIBNX)/include -D__SWITCH__
LDFLAGS  := -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map \
            -Wl,--gc-sections
LIBPATHS := $(OVERLAY_LIBPATHS) -L$(PORTLIBS)/lib -L$(LIBNX)/lib
LIBS     := $(SDL_LIBS) -lnx

SRC      := $(shell find source -name '*.c') third_party/cjson/cJSON.c
SMB2_SRC := $(wildcard third_party/libsmb2/lib/*.c)
OBJ      := $(SRC:%.c=$(BUILD)/%.o)
SMB2_OBJ := $(SMB2_SRC:%.c=$(BUILD)/%.o)

.PHONY: all clean
all: $(TARGET).nro

$(BUILD)/third_party/libsmb2/%.o: third_party/libsmb2/%.c
	@mkdir -p $(dir $@)
	@echo $<
	@$(CC) $(SMB2_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	@echo $<
	@$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/libsmb2.a: $(SMB2_OBJ)
	@rm -f $@
	@$(AR) rcs $@ $^

$(BUILD)/$(TARGET).elf: $(OBJ) $(BUILD)/libsmb2.a
	@echo linking $(notdir $@)
	@$(CC) $(LDFLAGS) $(OBJ) $(BUILD)/libsmb2.a $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/$(TARGET).nacp:
	@mkdir -p $(BUILD)
	@nacptool --create "$(APP_TITLE)" "$(APP_AUTHOR)" "$(APP_VERSION)" $@

$(TARGET).nro: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).nacp
	@elf2nro $< $@ --icon=$(ICON) --nacp=$(BUILD)/$(TARGET).nacp
	@echo built ... $(notdir $@)

clean:
	rm -rf $(BUILD) $(TARGET).nro

-include $(OBJ:.o=.d) $(SMB2_OBJ:.o=.d)
