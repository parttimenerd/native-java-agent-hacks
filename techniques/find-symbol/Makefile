# find-symbol — standalone C++ demo (no JVM): builds and runs build/demo.
# The demo exits non-zero and does not print "PASS: find-symbol" if any check fails.
include ../../common.mk

NAME          = find-symbol
BUILD_DIR     = build
DEMO          = $(BUILD_DIR)/demo
DEMO_CXXFLAGS = -std=c++17 -O1 -Wall
# dl_iterate_phdr needs -ldl on older glibc; nothing extra on macOS.
DEMO_LDLIBS   = $(if $(filter Linux,$(UNAME_S)),-ldl)

.PHONY: all run test check clean

all: $(DEMO)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(DEMO): demo.cpp | $(BUILD_DIR)
	$(CXX) $(DEMO_CXXFLAGS) -o $@ demo.cpp $(DEMO_LDLIBS)
	@echo "Built: $@"

# Full demo output; fails if the demo exits non-zero.
run test: $(DEMO)
	./$(DEMO)

# Quiet: prints only PASS/FAIL (full output on failure).
check: $(DEMO)
	@out=$$(./$(DEMO) 2>&1) && printf '%s\n' "$$out" | grep -qx 'PASS: $(NAME)' \
	  && echo "PASS: $(NAME)" \
	  || { printf '%s\n' "$$out"; echo "FAIL: $(NAME)"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
