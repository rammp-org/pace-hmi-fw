# Host L1 app for components/feedback's click sound (rules in tests/host/common.mk).
# `make test` | `make coverage` | `make clean`. The haptics need the chip: the bench checks them.
#
# legacy_sound.cpp is the release's code, kept as the oracle for FBK-010.

NAME := feedback
HERE := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO ?= $(abspath $(HERE)/../../..)

COMP := $(REPO)/components/feedback

SRCS_UNDER_TEST := $(COMP)/src/click_sound.cpp
TEST_SRCS       := $(HERE)/test_click_sound.cpp \
                   $(HERE)/legacy_sound.cpp
INCLUDES        := $(HERE) $(COMP)/include

include $(REPO)/tests/host/common.mk
