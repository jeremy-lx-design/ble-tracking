# Convenience wrapper around CMake (desktop) and ESP-IDF (firmware).
#
#   make app run              build and start the desktop app
#   make editor run-editor    build and start the scene editor (SCENE=path/to.scene.json)
#   make hub                  build the hub
#   make all                  build app, editor and hub
#   make firmware             build node firmware      (needs the ESP-IDF environment)
#   make flash PORT=COM4      flash a node over USB    (needs the ESP-IDF environment)
#   make clean
#
# CONFIG=Debug keeps a console window with logs (default: Release).

CONFIG ?= Release
BUILD  ?= build
SCENE  ?=
PORT   ?=
TARGET ?= esp32s3

ifeq ($(OS),Windows_NT)
  # Visual Studio generator: one build tree, binaries in <target>/<config>/
  BINDIR = $(BUILD)/$(1)/$(CONFIG)/$(2).exe
  # Forward slashes work when make runs recipes through sh (Git for Windows);
  # cmd.exe needs backslashes.
  ifneq ($(findstring sh,$(notdir $(SHELL))),)
    fix  = $(1)
  else
    fix  = $(subst /,\,$(1))
  endif
else
  BINDIR = $(BUILD)/$(1)/$(2)
  fix    = $(1)
  CMAKE_ARGS += -DCMAKE_BUILD_TYPE=$(CONFIG)
endif

APP_BIN    := $(call BINDIR,app,bletrack)
EDITOR_BIN := $(call BINDIR,editor,bletrack-scene)
HUB_BIN    := $(call BINDIR,hub,bletrack-hub)

.PHONY: all app editor hub run run-editor configure firmware flash clean

all: configure
	cmake --build $(BUILD) --config $(CONFIG)

configure: $(BUILD)/CMakeCache.txt

$(BUILD)/CMakeCache.txt:
	cmake -S . -B $(BUILD) $(CMAKE_ARGS)

app: configure
	cmake --build $(BUILD) --config $(CONFIG) --target bletrack

editor: configure
	cmake --build $(BUILD) --config $(CONFIG) --target bletrack-scene

hub: configure
	cmake --build $(BUILD) --config $(CONFIG) --target bletrack-hub

run: app
	$(call fix,$(APP_BIN))

run-editor: editor
	$(call fix,$(EDITOR_BIN)) $(SCENE)

firmware:
	cd firmware && $(if $(wildcard firmware/sdkconfig),,idf.py set-target $(TARGET) &&) idf.py build

flash:
	cd firmware && idf.py $(if $(PORT),-p $(PORT)) flash

clean:
	cmake -E rm -rf $(BUILD)
