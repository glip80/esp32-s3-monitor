# ---------------------------------------------------------------------------
# esp32-s3-monitor
# ---------------------------------------------------------------------------
# Every recipe re-sources the ESP-IDF environment so the Makefile works from a
# plain shell. Override ACTIVATE if EIM installed a different version.
# ---------------------------------------------------------------------------
SHELL    := /bin/bash
ACTIVATE ?= $(HOME)/.espressif/tools/activate_idf_v5.5.6.sh
PORT     ?=
IDF      = source $(ACTIVATE) >/dev/null 2>&1 && idf.py -B build $(if $(PORT),-p $(PORT),)

.PHONY: help build app flash monitor flash-monitor menuconfig size clean fullclean erase ports version sim sim-shot sim-check

help:
	@echo "make build          configure and compile"
	@echo "make flash          flash over USB; auto-detects the port"
	@echo "make flash PORT=... pin a specific port, e.g. /dev/cu.wchusbserial1420"
	@echo "make monitor        serial console, Ctrl+] to quit"
	@echo "make flash-monitor  flash then open the console"
	@echo "make ports          list serial ports with their USB IDs"
	@echo "make menuconfig     configure Wi-Fi, Home Assistant and the dashboard name"
	@echo "make version        print the firmware version from CMakeLists.txt"
	@echo "make size           component size report"
	@echo "make sim            run the UI on the host, no flash, no board"
	@echo "make sim-shot       render one deterministic frame to sim/build/sim-shot.ppm"
	@echo "make sim-check      assert the simulator still renders and taps"
	@echo "make erase          erase the whole flash"
	@echo "make clean          remove build artefacts (keeps sdkconfig)"

build:
	@$(IDF) build

flash:
	@$(IDF) flash

monitor:
	@$(IDF) monitor

flash-monitor:
	@$(IDF) flash monitor

menuconfig:
	@$(IDF) menuconfig

size:
	@$(IDF) size

sim:
	@$(MAKE) -C sim run

sim-shot:
	@$(MAKE) -C sim shot

sim-check:
	@$(MAKE) -C sim check

ports:
	@source $(ACTIVATE) >/dev/null 2>&1 && python -m serial.tools.list_ports -v || true

version:
	@awk -F'"' '/^set\(PROJECT_VER/ {print $$2}' CMakeLists.txt

clean:
	@$(IDF) fullclean

erase:
	@$(IDF) erase-flash
