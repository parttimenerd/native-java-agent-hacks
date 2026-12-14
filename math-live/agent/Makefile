# Builds the math-live JVMTI agent into build/. Driven by ../Makefile, which
# owns the test/check targets (they need the REPL jar too).
include ../../common.mk

BUILD_DIR = build
TARGET    = $(BUILD_DIR)/libmath_live.$(LIB_EXT)
# Machine-code stub generator: one source per target architecture.
ARCH     := $(shell uname -m)
ifeq ($(filter $(ARCH),arm64 aarch64),)
STUB     = x86_64_stubs
else
STUB     = aarch64_stubs
endif
SRCS      = math_live_agent.cpp $(STUB).cpp http_server.cpp
HDRS      = math_live.h aarch64_stubs.h x86_64_stubs.h http_server.h ui_html.h

.PHONY: all clean

all: $(TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET): $(SRCS) $(HDRS) $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(SRCS)
	@echo "Built: $@"

clean:
	rm -rf $(BUILD_DIR)
