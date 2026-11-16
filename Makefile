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

.PHONY: help build app flash monitor flash-monitor menuconfig size layout-check layout-self-test clean fullclean erase ports version test sim sim-shot sim-check \
        provision macmon-install macmon-status macmon-uninstall macmon-ip

help:
	@echo "make build          configure and compile"
	@echo "make flash          flash over USB; auto-detects the port"
	@echo "make flash PORT=... pin a specific port, e.g. /dev/cu.wchusbserial1420"
	@echo "make monitor        serial console, Ctrl+] to quit"
	@echo "make flash-monitor  flash then open the console"
	@echo "make provision      copy Wi-Fi/HA/camera/oMLX credentials from the env into sdkconfig"
	@echo "make ports          list serial ports with their USB IDs"
	@echo "make macmon-install install the Mac metrics agent (login item, no sudo)"
	@echo "make macmon-status  is the agent up, and on which URL"
	@echo "make macmon-ip      print the Mac address the board should poll"
	@echo "make menuconfig     configure Wi-Fi, Home Assistant and the dashboard name"
	@echo "make version        print the firmware version from CMakeLists.txt"
	@echo "make size           component size report"
	@echo "make layout-check   assert the partition table and image fit (host only)"
	@echo "make layout-self-test  run the layout gate's committed fixtures (host only)"
	@echo "make sim            run the UI on the host, no flash, no board"
	@echo "make sim-shot       render one deterministic frame to sim/build/sim-shot.ppm"
	@echo "make sim-check      assert the simulator still renders and taps"
	@echo "make test           all three host gates: sim-check, ai-test, audio-test"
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

# Credentials live in sdkconfig (gitignored) and are rendered from the
# environment by tools/provision.py; see the README's Configure section.
provision:
	@python3 tools/provision.py $(ARGS)

menuconfig:
	@$(IDF) menuconfig

size:
	@$(IDF) size

# Host-only gate: reads partitions.csv and the image from the last `make build`;
# no ESP-IDF environment and no board. Run it after any size-changing change.
layout-check:
	@python3 tools/check_layout.py --assert

# The gate's own guard: the committed fixtures in tools/layout_fixtures/ must
# all be rejected (and partitions.csv must pass) without a build.
layout-self-test:
	@python3 tools/check_layout.py --self-test

sim:
	@$(MAKE) -C sim run

sim-shot:
	@$(MAKE) -C sim shot

sim-check:
	@$(MAKE) -C sim check

# Every host-side gate in one place. The three live in sim/Makefile because they
# link the UI and the pure parsers against the host compiler, not the board.
test:
	@$(MAKE) -C sim check ai-test audio-test

ports:
	@source $(ACTIVATE) >/dev/null 2>&1 && python -m serial.tools.list_ports -v || true

# ---------------------------------------------------------------------------
# Mac side: the JSON endpoint the MAC tab polls. Independent of the firmware.
# ---------------------------------------------------------------------------
macmon-install:
	@tools/macmon/install.sh install

macmon-status:
	@tools/macmon/install.sh status

macmon-uninstall:
	@tools/macmon/install.sh uninstall

macmon-ip:
	@tools/macmon/install.sh ip

version:
	@awk -F'"' '/^set\(PROJECT_VER/ {print $$2}' CMakeLists.txt

clean:
	@$(IDF) fullclean

erase:
	@$(IDF) erase-flash
