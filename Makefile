FLATPAK_APP ?= cc.arduino.IDE2
ARDUINO_CLI ?= flatpak run --command=/app/arduino-ide/resources/app/lib/backend/resources/arduino-cli $(FLATPAK_APP)
FQBN ?= esp32:esp32:esp32c3:CDCOnBoot=cdc
SKETCH_DIR ?= teste_latencia_sinal
PORT ?=
BAUD ?= 115200
ROLE ?= initiator
PHY_RATE ?= 1M
BUILD_DIR ?= $(HOME)/.cache/esp32c3-wifi-test/$(notdir $(SKETCH_DIR))/$(ROLE)/$(PHY_RATE)

ifeq ($(ROLE),initiator)
	ROLE_VALUE := 1
else ifeq ($(ROLE),responder)
	ROLE_VALUE := 0
else
	$(error ROLE must be 'initiator' or 'responder', got '$(ROLE)')
endif

ifeq ($(PHY_RATE),1M)
	PHY_RATE_VALUE := WIFI_PHY_RATE_1M_L
else ifeq ($(PHY_RATE),2M)
	PHY_RATE_VALUE := WIFI_PHY_RATE_2M_L
else ifeq ($(PHY_RATE),5M5)
	PHY_RATE_VALUE := WIFI_PHY_RATE_5M_L
else ifeq ($(PHY_RATE),11M)
	PHY_RATE_VALUE := WIFI_PHY_RATE_11M_L
else
	$(error PHY_RATE must be one of '1M', '2M', '5M5' or '11M', got '$(PHY_RATE)')
endif

ROLE_BUILD_PROPERTY = compiler.cpp.extra_flags=-DESP_NOW_TEST_IS_INITIATOR=$(ROLE_VALUE) -DESP_NOW_TEST_PHY_RATE=$(PHY_RATE_VALUE)


.PHONY: all core compile upload monitor

all: compile

core:
	$(ARDUINO_CLI) core list

compile:
	$(ARDUINO_CLI) compile --fqbn "$(FQBN)" --build-path "$(BUILD_DIR)" --build-property "$(ROLE_BUILD_PROPERTY)" "$(SKETCH_DIR)"

upload:
	@test -n "$(PORT)" || { echo "Informe a porta serial: make upload PORT=/dev/ttyACM0" >&2; exit 2; }
	$(ARDUINO_CLI) compile --fqbn "$(FQBN)" --build-path "$(BUILD_DIR)" --build-property "$(ROLE_BUILD_PROPERTY)" "$(SKETCH_DIR)"
	$(ARDUINO_CLI) upload  --fqbn "$(FQBN)" --port "$(PORT)" --build-path "$(BUILD_DIR)" "$(SKETCH_DIR)"

monitor:
	@test -n "$(PORT)" || { echo "Informe a porta serial: make monitor PORT=/dev/ttyACM0" >&2; exit 2; }
	$(ARDUINO_CLI) monitor --port "$(PORT)" --config "$(BAUD)" --raw
