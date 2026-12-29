# Host L1 app for components/hmi_format (AGENT_BRIEF host L1 contract; rules in
# tests/host/common.mk). `make test` | `make coverage` | `make clean`.
#
# legacy_format.cpp is the pre-move code, kept as the oracle the goldens were recorded from and
# the differential cases (FMT-015..020) compare against. It prints with LVGL's own printf, so
# LVGL's lv_sprintf_builtin.c (the one the firmware ran, CONFIG_LV_USE_BUILTIN_SPRINTF=1) is
# compiled here as third-party C with LVGL's defaults (LV_CONF_SKIP): only %d and %s are used,
# which no lv_conf option changes.
#
# legacy_screens.cpp is the same kind of oracle for the Internet
# screen's text helpers (FMT-109..). Those printed with fmt, so it includes espp's format.hpp
# (header-only fmt 12.1, as main/ does); it is third-party, so its headers are -isystem.

NAME := hmi_format
HERE := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO ?= $(abspath $(HERE)/../../..)

COMP     := $(REPO)/components/hmi_format
LVGL_DIR := $(REPO)/managed_components/lvgl__lvgl

SRCS_UNDER_TEST := $(COMP)/src/battery.cpp \
                   $(COMP)/src/diag.cpp \
                   $(COMP)/src/motor.cpp \
                   $(COMP)/src/net.cpp \
                   $(COMP)/src/speed.cpp \
                   $(COMP)/src/stepper.cpp \
                   $(COMP)/src/topbar.cpp
TEST_SRCS       := $(HERE)/test_hmi_format.cpp \
                   $(HERE)/test_status.cpp \
                   $(HERE)/legacy_format.cpp \
                   $(HERE)/lvgl_host_shim.cpp \
                   $(HERE)/test_screens.cpp \
                   $(HERE)/legacy_screens.cpp
INCLUDES        := $(HERE) $(COMP)/include $(REPO)/components/settings/include # settings_spec.h only
SYS_INCLUDES    := $(REPO)/managed_components/espp__format/include \
                   $(REPO)/managed_components/espp__format/detail/fmt/include
COVER_SRCS      := $(SRCS_UNDER_TEST)

include $(REPO)/tests/host/common.mk

# LVGL's printf: C, built with gcc and the sanitizers like Unity; its warnings are not ours.
LVGL_PRINTF_OBJ := $(OUT)/obj/lvgl/lv_sprintf_builtin.c.o
OBJS += $(LVGL_PRINTF_OBJ)
$(BIN): $(LVGL_PRINTF_OBJ)
$(LVGL_PRINTF_OBJ): $(LVGL_DIR)/src/stdlib/builtin/lv_sprintf_builtin.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_UNITY) -DLV_CONF_SKIP -c $< -o $@

# The oracle is the release's text, warnings and all: gcc cannot see that its "%ld%%" is clamped.
$(OUT)/obj/$(patsubst /%,%,$(HERE))/legacy_format.cpp.o: CXX_WARN := $(WARN_FLAGS) -Wno-format-truncation
