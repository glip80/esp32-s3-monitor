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
        provision provision-board push-creds-test certs certs-dev macmon-install macmon-status macmon-uninstall macmon-ip \
        backend-test backend-up backend-down backend-logs backend-state backend-provision

help:
	@echo "make build          configure and compile"
	@echo "make flash          flash over USB; auto-detects the port"
	@echo "make flash PORT=... pin a specific port, e.g. /dev/cu.wchusbserial1420"
	@echo "make monitor        serial console, Ctrl+] to quit"
	@echo "make flash-monitor  flash then open the console"
	@echo "make provision      write firmware sdkconfig and backend/.env from the env"
	@echo "make provision-board PORT=...  push a mode-600 name=value payload over serial (silent values)"
	@echo "make ports          list serial ports with their USB IDs"
	@echo "make macmon-install install the Mac metrics agent (login item, no sudo)"
	@echo "make macmon-status  is the agent up, and on which URL"
	@echo "make macmon-ip      print the Mac address the board should poll"
	@echo "make menuconfig     configure Wi-Fi, Home Assistant and the dashboard name"
	@echo "make version        print the firmware version from CMakeLists.txt"
	@echo "make size           component size report"
	@echo "make layout-check   assert the partition table and image fit (host only)"
	@echo "make layout-self-test  run the layout gate's committed fixtures (host only)"
	@echo "make certs          mint the local CA, hub leaf and board leaf (backend/certs)"
	@echo "make certs ARGS=--force  re-mint; required to change an address"
	@echo "make certs-dev      mint a 30-day set in backend/certs-dev, never trusted by the firmware"
	@echo "make backend-test   run the hub pytest suite"
	@echo "make backend-provision write backend/.env and refresh board-creds (mode 600)"
	@echo "make backend-up     build and start the hub on https://hub.local:8097"
	@echo "make backend-state  show the hub container's health"
	@echo "make backend-logs   follow the hub container's log"
	@echo "make backend-down   stop the hub container (the /data volume stays)"
	@echo "make sim            run the UI on the host, no flash, no board"
	@echo "make sim-shot       render one deterministic frame to sim/build/sim-shot.ppm"
	@echo "make sim-check      assert the simulator still renders and taps"
	@echo "make test           host gates: sim-check, ai-test, audio-test, console-test, push-creds-test"
	@echo "make erase          erase the whole flash"
	@echo "make clean          remove build artefacts (keeps sdkconfig)"

# certs first: tools/certs.sh reads the addresses from backend/.env (or its
# defaults) and (re)installs the firmware copy under main/net/certs/. CMake
# also bootstraps the bundle for a bare `idf.py build`, but only this path
# honours an edited backend/.env before configure embeds the files.
build: certs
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

# Push the five application credentials over the serial console. The values
# travel in the payload file and on the wire, never through this shell's argv
# or its output. Requires pyserial.
provision-board:
	@test -n "$(PORT)" || { echo "PORT is required: make provision-board PORT=/dev/cu.wchusbserial1420"; exit 2; }
	@python3 tools/push_creds.py --port "$(PORT)" \
	    $(if $(BAUD),--baud "$(BAUD)",) $(if $(PAYLOAD),--payload "$(PAYLOAD)",)

push-creds-test:
	@python3 tools/test_push_creds.py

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

# Every host-side gate in one place. The four live in sim/Makefile because they
# link the UI and the pure parsers against the host compiler, not the board.
# console-test includes ota_switch_test, so the switch helper is CI-protected;
# push-creds-test proves the serial helper never prints a value.
test:
	@$(MAKE) -C sim check ai-test audio-test console-test
	@python3 tools/test_push_creds.py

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

# ---------------------------------------------------------------------------
# Hub TLS: one local CA, a leaf for the hub and a leaf for the board. The board
# copies under main/net/certs/ are what the firmware bundles. Both directories
# are git-ignored; override the addresses with HUB_HOST/HUB_IP/BOARD_HOST/BOARD_IP.
# certs-dev writes backend/certs-dev/ and main/net/certs-dev/ instead: that set
# expires in 30 days and is never trusted by the firmware, so it must not go
# into a board build.
# ---------------------------------------------------------------------------
certs:
	@tools/certs.sh $(ARGS)

certs-dev:
	@tools/certs.sh --dev $(ARGS)

# ---------------------------------------------------------------------------
# Hub: the FastAPI backend the panel polls. `make certs` must have run once so
# compose can mount hub.crt, hub.key and ca.crt; `make backend-provision`
# writes backend/.env and refreshes the board-creds payload from the same
# resolved rows (so rotating PANEL_TOKEN updates both). Both files are
# git-ignored and mode 600.
# ---------------------------------------------------------------------------
backend-test:
	@cd backend && uv run pytest -v

backend-provision:
	@python3 tools/provision.py --backend-only $(ARGS)

backend-up:
	@cd backend && docker compose up -d --build

backend-down:
	@cd backend && docker compose down

backend-logs:
	@cd backend && docker compose logs -f --tail=100

backend-state:
	@cd backend && docker compose ps

version:
	@awk -F'"' '/^set\(PROJECT_VER/ {print $$2}' CMakeLists.txt

clean:
	@$(IDF) fullclean

erase:
	@$(IDF) erase-flash
