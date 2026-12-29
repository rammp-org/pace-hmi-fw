# Host L1 app for components/stick (rules in tests/host/common.mk).
#   make test | make coverage | make clean

NAME := stick
HERE := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO ?= $(abspath $(HERE)/../../..)

MC := $(REPO)/managed_components

SRCS_UNDER_TEST  := $(REPO)/components/stick/src/stick_pipeline.cpp
TEST_SRCS        := $(HERE)/test_stick.cpp $(HERE)/legacy_stick.cpp
THIRD_PARTY_SRCS := $(REPO)/components/joystick/src/joystick.cpp $(MC)/espp__logger/src/logger.cpp
INCLUDES         := $(REPO)/components/stick/include $(HERE)
SYS_INCLUDES     := $(REPO)/components/joystick/include \
                    $(MC)/espp__base_component/include \
                    $(MC)/espp__logger/include \
                    $(MC)/espp__format/include \
                    $(MC)/espp__format/detail/fmt/include \
                    $(MC)/espp__math/include
HEADERS          := $(REPO)/components/stick/include/stick/stick_pipeline.hpp \
                    $(REPO)/components/stick/include/stick/button_edges.hpp
COVER_SRCS       := $(SRCS_UNDER_TEST) $(HEADERS)

COVERAGE_PLAIN := 1

include $(REPO)/tests/host/common.mk

# The release's code was never built with -Wconversion, and its copy stays verbatim.
$(call obj_of,$(HERE)/legacy_stick.cpp): CXX_WARN := $(WARN_FLAGS) -Wno-conversion

# cycle() and the button's edges are in headers, so their counters live in the test's object.
# gcov_summary.py looks for <source>.o and the .gcno/.gcda beside it: give each header those
# names. Remade on every coverage run (`coverage` deletes *.gcda).
ifeq ($(COVERAGE),1)
TEST_OBJ := $(call obj_of,$(HERE)/test_stick.cpp)
.PHONY: header-cov-links
header-cov-links: $(TEST_OBJ)
	@for obj in $(call obj_of,$(HEADERS)); do \
	  mkdir -p $$(dirname $$obj) && ln -sf $(TEST_OBJ) $$obj && \
	  ln -sf $(TEST_OBJ:.o=.gcno) $${obj%.o}.gcno && \
	  ln -sf $(TEST_OBJ:.o=.gcda) $${obj%.o}.gcda; \
	done
test: header-cov-links
endif
