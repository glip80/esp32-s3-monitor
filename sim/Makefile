# ---------------------------------------------------------------------------
# Host simulator for the dashboard UI
# ---------------------------------------------------------------------------
# make            build and open the 800x480 window
# make shot       render one deterministic frame to build/sim-shot.ppm
# make clean      drop the objects (LVGL included)
#
# The UI compiles from ../main/ui, unmodified, against the same LVGL 9.6 tree the
# panel links, with sim/lv_conf.h and the ESP-IDF stand-ins in sim/include. Only
# the panel driver, the touch controller and the data sources differ.
# ---------------------------------------------------------------------------
SHELL := /bin/bash

BUILD    ?= build
LVGL_DIR ?= $(abspath ../managed_components/lvgl__lvgl)
CC       ?= clang

SDL_CONFIG ?= $(shell command -v sdl2-config 2>/dev/null || echo /opt/homebrew/opt/sdl2/bin/sdl2-config)
SDL_CFLAGS := $(shell $(SDL_CONFIG) --cflags)
SDL_LIBS   := $(shell $(SDL_CONFIG) --libs)

VERSION := $(shell git -C .. describe --always --dirty 2>/dev/null || echo sim)

CFLAGS   := -std=gnu11 -O2 -g -Wall -Wno-unused-parameter -fno-omit-frame-pointer
CFLAGS   += -DLV_CONF_INCLUDE_SIMPLE -DMONITOR_VERSION='"$(VERSION)"'
# IDF force-includes sdkconfig.h into every component source; do the same so the
# UI sees CONFIG_MONITOR_* exactly as it does on the panel.
CFLAGS   += -include sdkconfig.h
INCLUDES := -I. -Iinclude -I$(LVGL_DIR) -I$(LVGL_DIR)/include \
            -I../main/ui -I../main -I../main/net

UI_SRC  := $(wildcard ../main/ui/ui_*.c)
APP_SRC := $(wildcard *.c) $(UI_SRC)
APP_OBJ := $(addprefix $(BUILD)/app/,$(notdir $(APP_SRC:.c=.o)))

LVGL_SRC := $(shell find $(LVGL_DIR)/src -name '*.c')
LVGL_OBJ := $(patsubst $(LVGL_DIR)/src/%.c,$(BUILD)/lvgl/%.o,$(LVGL_SRC))

vpath %.c $(sort $(dir $(APP_SRC)))

.PHONY: all run shot clean

all: $(BUILD)/sim

$(BUILD)/sim: $(APP_OBJ) $(BUILD)/liblvgl.a
	$(CC) $(APP_OBJ) $(BUILD)/liblvgl.a $(SDL_LIBS) -lm -lpthread -o $@
	@echo "sim: built $@ ($(VERSION))"

$(BUILD)/app/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) $(SDL_CFLAGS) -c $< -o $@

# LVGL is third-party and warning-noisy at -Wall; keep its output quiet and let
# the app's own sources be the strict ones.
$(BUILD)/lvgl/%.o: $(LVGL_DIR)/src/%.c
	@mkdir -p $(dir $@)
	@$(CC) -std=gnu11 -O2 -g -w -DLV_CONF_INCLUDE_SIMPLE $(INCLUDES) $(SDL_CFLAGS) -c $< -o $@

$(BUILD)/liblvgl.a: $(LVGL_OBJ)
	@ar rcs $@ $^

run: all
	@./$(BUILD)/sim

shot: all
	@./$(BUILD)/sim --shot $(BUILD)/sim-shot.ppm

clean:
	@rm -rf $(BUILD)
