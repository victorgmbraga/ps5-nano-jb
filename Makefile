# Native installer for offline PS5 WebKit kstuff-ng shortcut apps (PS5 Nano JB).
PYTHON := python3
LOADER ?= $(if $(wildcard third_party/ps5-webkit-remote-loader/installer/common/common.mk),third_party/ps5-webkit-remote-loader,../..)
INSTALLER_COMMON := $(LOADER)/installer/common
include $(INSTALLER_COMMON)/common.mk
SDK ?= $(or $(PS5_PAYLOAD_SDK),/opt/ps5-payload-sdk)
CC := $(SDK)/bin/prospero-clang
STRIP := $(SDK)/bin/prospero-strip
TARGET := $(SDK)/target
CFLAGS := -Os -Wall -ffunction-sections -fdata-sections -Iinclude -I$(INSTALLER_COMMON) -I$(TARGET)/include
LDFLAGS := -Wl,--gc-sections
LIBS := $(TARGET)/lib/libmicrohttpd.a -L$(TARGET)/lib -lpthread \
        -lSceNetCtl -lSceUserService -lSceSystemService -lSceAppInstUtil
# The shared installer helper follows symlinks while clearing WebKit data;
# use the hardened product-specific cleaner instead.
COMMON_SRCS := $(filter-out $(INSTALLER_COMMON)/webkit_cleaner.c,$(INSTALLER_COMMON_SRCS))
SRCS := src/main.c src/http_server.c src/http_policy.c src/webkit_cleaner.c src/browser_close.c src/proc_find.c $(COMMON_SRCS)
ELF := installer.elf

# Active build profile (profiles/<name>.json or path to a JSON profile).
PROFILE ?= nano-jb
export PROFILE
PROFILE_HEADER := include/wkali_profile.h
PROFILE_MK := build/profile.mk

ifneq ($(filter-out clean,$(MAKECMDGOALS))$(if $(MAKECMDGOALS),,all),)
_PROFILE_OK := $(shell $(PYTHON) tools/profile_config.py --sync-header --write-mk $(PROFILE_MK) && echo ok)
ifneq ($(_PROFILE_OK),ok)
$(error Invalid or unknown PROFILE '$(PROFILE)'. Check profiles/*.json)
endif
include $(PROFILE_MK)
else
_PROFILE_OK := $(shell $(PYTHON) tools/profile_config.py --write-mk $(PROFILE_MK) 2>/dev/null && echo ok)
ifeq ($(_PROFILE_OK),ok)
include $(PROFILE_MK)
endif
endif

# One version per make invocation, including dirty-tree builds.
ifndef BUILD_VERSION
BUILD_VERSION := $(shell $(PYTHON) tools/gen_version.py --print)
endif
export BUILD_VERSION

APP_PAGE := build/autoloader/index.html
STAGE := frontend/dist
REGISTRY := include/file_registry.h include/file_registry.c
ICONS := assets/icon0.png

# Optional cache-repair hardware test builds; use make clean all when changing.
SIMULATE ?= 0
ifneq ($(SIMULATE),0)
CFLAGS += -DINSTALLER_SIMULATE_CACHE_CORRUPTION=$(SIMULATE)
endif

SQLITE_DIR := build/deps/sqlite
SQLITE_C := $(SQLITE_DIR)/sqlite3.c
SQLITE_H := $(SQLITE_DIR)/sqlite3.h
SQLITE_OBJ := build/sqlite3.o
CFLAGS += -I$(SQLITE_DIR)
EXTRA_ELF_OBJS := $(SQLITE_OBJ)
ifeq ($(PROFILE_HOME_PLACEMENT),1)
SRCS += src/home_placement.c
endif
ifeq ($(PROFILE_CONFIGURE_LOCAL_DNS),1)
SRCS += src/local_dns.c
endif
COMPANION_BUILD := build/companion
COMPANION_H := $(COMPANION_BUILD)/companion_asset.h
EXTRA_ELF_DEPS :=
EXTRA_LAUNCHER_DEPS :=
ifeq ($(PROFILE_HAS_COMPANION),1)
SRCS += src/companion_install.c \
        third_party/ps5-elfldr/elfldr.c \
        third_party/ps5-elfldr/pt.c \
        third_party/ps5-elfldr/notify.c
CFLAGS += -I$(COMPANION_BUILD) -Ithird_party/ps5-elfldr
EXTRA_ELF_DEPS += $(COMPANION_H)
endif
ifeq ($(PROFILE_HAS_SHELL_ICON),1)
ICONS += $(SHELL_ICON_PNG)
SRCS += src/shell_icon_sync.c
EXTRA_ELF_DEPS += $(SHELL_ICON_PNG)
EXTRA_LAUNCHER_DEPS += $(SHELL_ICON_PNG) tools/patch_elf_icon.py
endif

all: $(ELF)

profile:
	$(PYTHON) tools/profile_config.py --sync-header --json

version:
	$(PYTHON) tools/gen_version.py

print-version:
	@echo $(BUILD_VERSION)

test:
	$(PYTHON) tools/test_profiles.py
	$(PYTHON) tools/test_modular_build.py
	$(PYTHON) tools/test_http_policy.py
	$(PYTHON) tools/test_webkit_cleaner.py
	$(PYTHON) tools/test_browser_close.py
	$(PYTHON) tools/test_combo_runner.py
	$(PYTHON) tools/test_elfldr_loopback.py
	$(PYTHON) tools/test_shellcore_guard.py
	$(PYTHON) tools/test_shellui_hide.py
	$(PYTHON) tools/test_home_placement.py
	$(PYTHON) tools/test_local_dns.py
	$(PYTHON) tools/test_companion_install.py
	$(PYTHON) tools/test_shell_icon.py
	$(PYTHON) tools/test_manifest.py
	node tools/test_installer.js
	node tools/test_selection_flow.js

# Run on Linux or in the SDK container; PS5 services are stubbed.
test-native:
	$(PYTHON) $(LOADER)/tools/installer_common_test.py

icons: $(ICONS)
assets/icon0.png: $(PROFILE_ICON) $(PROFILE_HEADER) tools/gen_icons.py
	$(PYTHON) tools/gen_icons.py

ifeq ($(PROFILE_HAS_SHELL_ICON),1)
$(SHELL_ICON_PNG): $(SHELL_ICON_SRC) $(PROFILE_HEADER) tools/gen_icons.py
	$(PYTHON) tools/gen_icons.py --input $(SHELL_ICON_SRC) --output $@
endif

payload-deps:
	./tools/download_deps.sh

$(PAYLOAD_DEPS_STAMP): $(PROFILE_FILE) tools/download_deps.sh
	@mkdir -p $(dir $@)
	./tools/download_deps.sh
	@touch $@

$(PAYLOAD_BINS): $(PAYLOAD_DEPS_STAMP)
	@test -s $@ || ./tools/download_deps.sh
	@test -s $@

ifeq ($(PROFILE_HAS_COMPANION),1)
$(COMPANION_BIN): $(PAYLOAD_DEPS_STAMP)
	@test -s $@ || ./tools/download_deps.sh
	@test -s $@

$(COMPANION_H): $(COMPANION_BIN) tools/gen_companion_asset.py
	$(PYTHON) tools/gen_companion_asset.py \
	    --input $(COMPANION_BIN) \
	    --out-dir $(COMPANION_BUILD) \
	    --incbin-path $(COMPANION_BUILD)/companion.bin
endif

$(PAYLOAD_LAUNCHER): $(PAYLOAD_BINS) $(EXTRA_LAUNCHER_DEPS) $(PROFILE_FILE) $(PROFILE_HEADER) $(INSTALLER_COMMON)/inflate.c $(INSTALLER_COMMON)/inflate.h launcher/bootstrap.c launcher/runner.c launcher/runner_plan.c include/runner_plan.h launcher/elfldr_loopback.c launcher/elfldr_loopback_proto.c include/elfldr_loopback.h launcher/shellcore_guard.c include/shellcore_guard.h launcher/shellui_hide.c launcher/shellui_hide_hooks.c launcher/shellui_hide_boot.S launcher/shellui_hide.ld include/shellui_hide.h include/shellui_hide_shared.h src/browser_close.c include/browser_close.h src/proc_find.c include/proc_find.h tools/build_launcher.sh $(wildcard third_party/ps5-elfldr/*.c third_party/ps5-elfldr/*.h)
	./tools/build_launcher.sh

# Homescreen page: the profile's payload is embedded in the one-shot launcher,
# so there is no target payload socket and no runtime listener.
page: $(PAYLOAD_LAUNCHER) $(PROFILE_HEADER)
	@mkdir -p build/autoloader
	$(PYTHON) tools/build_modular_page.py \
	    --output-dir build/autoloader \
	    --loader-dir $(LOADER) \
	    --version $(BUILD_VERSION) \
	    --elfldr-name $(PAYLOAD_LAUNCHER_NAME) \
	    --elfldr-bin $(PAYLOAD_LAUNCHER)

registry: version page
	rm -rf $(STAGE)
	@mkdir -p $(STAGE)/app/$(BUILD_VERSION)
	cp frontend/installer-page/index.html $(STAGE)/
	cp frontend/pointer/index.html $(STAGE)/app/index.html
	cp -R build/autoloader/. $(STAGE)/app/$(BUILD_VERSION)/
	$(PYTHON) tools/gen_file_registry.py $(STAGE) $(word 1,$(REGISTRY)) $(word 2,$(REGISTRY))

$(SQLITE_C): tools/download_sqlite.sh
	./tools/download_sqlite.sh
	@test -s $(SQLITE_C) && test -s $(SQLITE_H)

$(SQLITE_H): $(SQLITE_C)
	@test -s $@ || ./tools/download_sqlite.sh
	@test -s $@

$(SQLITE_OBJ): $(SQLITE_C) $(SQLITE_H)
	@mkdir -p $(dir $@)
	$(CC) -Os -ffunction-sections -fdata-sections -I$(SQLITE_DIR) \
	    -DSQLITE_THREADSAFE=1 -DSQLITE_OMIT_LOAD_EXTENSION=1 -DSQLITE_ENABLE_JSON1=1 \
	    -c $(SQLITE_C) -o $@

$(ELF): registry icons $(EXTRA_ELF_DEPS) $(EXTRA_ELF_OBJS) $(SRCS) $(wildcard include/*.h) $(wildcard src/*.h) $(INSTALLER_COMMON_HEADERS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SRCS) include/file_registry.c $(EXTRA_ELF_OBJS) $(LIBS)
	$(STRIP) $@

dev: page
	$(PYTHON) -m http.server 8123 --bind 127.0.0.1 --directory build/autoloader

clean:
	rm -rf $(STAGE) build/autoloader build/launcher build/icons $(COMPANION_BUILD)
	rm -f $(ELF) $(REGISTRY) $(SQLITE_OBJ) include/wkali_version.h $(PROFILE_HEADER) $(PROFILE_MK) \
	      assets/param.json $(ICONS) frontend/installer-page/logo.svg $(PAYLOAD_LAUNCHER) build/deps/*/*-launcher.elf

.PHONY: all profile version print-version test test-native icons payload-deps page registry dev clean
