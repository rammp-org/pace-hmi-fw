# Host L1 app for components/drive_session (rules in tests/host/common.mk).
#   make test | make coverage | make clean

NAME := drive_session
HERE := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO ?= $(abspath $(HERE)/../../..)
CMP  := $(REPO)/components/drive_session

SRCS_UNDER_TEST := $(CMP)/src/drive_session.cpp $(CMP)/src/mib_view.cpp
TEST_SRCS       := $(HERE)/test_drive_session.cpp $(HERE)/legacy_drive.cpp
INCLUDES        := $(CMP)/include $(HERE)
SYS_INCLUDES    := $(REPO)/components/hmi_rtps_spec/include \
                   $(REPO)/external/rammp-rtps/components/rammp_rtps_messages/include
COVERAGE_PLAIN  := 1

include $(REPO)/tests/host/common.mk
