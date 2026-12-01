# Convenience wrapper around CMake (desktop) and ESP-IDF (firmware).
#
#   make app run              build and start the desktop app
#   make editor run-editor    build and start the scene editor (SCENE=path/to.scene.json)
#   make hub                  build the hub
#   make all                  build app, editor and hub
#   make firmware             build node firmware      (needs the ESP-IDF environment)
#   make flash PORT=COM4      flash a node over USB    (needs the ESP-IDF environment)
#   BOARD=ws-amoled-191       firmware / flash for another board (see libs/jcl-esp-boards/boards)
#   make clean
#
# CONFIG=Debug keeps a console window with logs (default: Release).

CONFIG ?= Release
BUILD  ?= build
SCENE  ?=
PORT   ?=
BOARD  ?= devkit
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
EDITOR_BIN := $(call BINDIR,editor,jcl-scene-editor)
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
	cmake --build $(BUILD) --config $(CONFIG) --target jcl-scene-editor

hub: configure
	cmake --build $(BUILD) --config $(CONFIG) --target bletrack-hub

run: app
	$(call fix,$(APP_BIN))

run-editor: editor
	$(call fix,$(EDITOR_BIN)) $(SCENE)

# BOARD=devkit (default) builds into firmware/build; other boards get their own
# build dir and sdkconfig, e.g. make firmware BOARD=ws-amoled-191
ifeq ($(BOARD),devkit)
IDF_BOARD :=
else
IDF_BOARD := -B build-$(BOARD) -D SDKCONFIG=sdkconfig.$(BOARD) -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;../libs/jcl-esp-boards/boards/$(BOARD).defaults"
endif

firmware:
ifeq ($(BOARD),devkit)
	cd firmware && $(if $(wildcard firmware/sdkconfig),,idf.py set-target $(TARGET) &&) idf.py build
else
	cd firmware && idf.py $(IDF_BOARD) build
endif

flash:
	cd firmware && idf.py $(IDF_BOARD) $(if $(PORT),-p $(PORT)) flash

clean:
	cmake -E rm -rf $(BUILD)
