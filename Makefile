AGENTS = gc-toggle thread-hider thread-namer tty-hijack npe-stub gc-disabler hotpatch safepoint-logger jit-suppressor heap-watermark-hooks \
	allocation-tracker capacity-monitor output-capturer thread-activity-logger vm-operation-logger \
	experiments/suspend-immunity experiments/intrinsic-killer experiments/thread-dump-annotator experiments/system-gc-guard \
	experiments/exception-suppressor experiments/jit-logger experiments/thread-dump-spy experiments/heap-watermark-cmd \
	experiments/jfr-throttle-override experiments/heap-dump-hijack experiments/memory-pool-faker \
	experiments/thread-dump-to-file-guard experiments/heap-dump-policy-guard experiments/heap-dump-redactor \
	experiments/gc-cause-logger experiments/oom-notifier experiments/redefine-watcher \
	experiments/explicit-gc-rate-limiter experiments/system-gc-interceptor \
	experiments/gc-phase-tracer experiments/class-init-tracer experiments/vmstructs-probe \
	experiments/structured-jvm-log-bridge experiments/attach-audit \
	experiments/heap-dumper-seam-probe experiments/heap-dumper-sanitizer \
	experiments/jfr-start-policy-guard \
	experiments/jfr-gz-writer

.PHONY: all build test check clean format format-check tidy $(AGENTS)

all: build

build:
	@for d in $(AGENTS); do \
	  echo "=== building $$d ==="; \
	  $(MAKE) -C $$d all || exit 1; \
	done
	$(MAKE) -C math-live all

test:
	@for d in $(AGENTS); do \
	  echo "=== testing $$d ==="; \
	  $(MAKE) -C $$d test || exit 1; \
	done

check:
	@for d in $(AGENTS); do \
	  $(MAKE) -C $$d check || exit 1; \
	done
	@echo "=== All checks passed ==="

clean:
	@for d in $(AGENTS) math-live; do \
	  $(MAKE) -C $$d clean 2>/dev/null || true; \
	done

# Convenience: build + test a single agent
gc-toggle thread-hider thread-namer tty-hijack npe-stub gc-disabler hotpatch safepoint-logger jit-suppressor heap-watermark-hooks:
	$(MAKE) -C $@ all
	$(MAKE) -C $@ test

# ── Lint / format (clang-format + clang-tidy) ────────────────────────────────
# Tools are pinned to LLVM 20 (see .github/workflows/ci.yml, which installs the
# clang-format / clang-tidy PyPI wheels). To use Homebrew LLVM locally:
#   make format-check tidy CLANG_FORMAT=/opt/homebrew/opt/llvm/bin/clang-format \
#                          CLANG_TIDY=/opt/homebrew/opt/llvm/bin/clang-tidy
# Resolve from PATH if present, otherwise fall back to the Homebrew LLVM prefix
# (matches the documented local setup: brew install llvm, no PATH entry).
CLANG_FORMAT ?= $(shell command -v clang-format 2>/dev/null || echo /opt/homebrew/opt/llvm/bin/clang-format)
CLANG_TIDY   ?= $(shell command -v clang-tidy 2>/dev/null || echo /opt/homebrew/opt/llvm/bin/clang-tidy)

include common.mk

# All tracked C++ sources; $(wildcard) drops entries that are tracked but
# deleted in the working tree (e.g. mid-refactor).
FMT_FILES := $(sort $(wildcard $(shell git ls-files '*.cpp' '*.cc' '*.h' '*.hpp')))

# clang-tidy runs on translation units only; headers are analyzed through the
# TUs that include them (HeaderFilterRegex in .clang-tidy keeps repo headers
# in scope). Excluded:
#   method-call-counter/method_call_counter.cpp - standalone demo with no build
#   target; its naked-function trampoline mixes asm with a C++ statement, which
#   Apple Clang accepts but upstream clang (= clang-tidy) rejects with a hard
#   error.
TIDY_EXCLUDE := method-call-counter/method_call_counter.cpp
TIDY_FILES := $(filter-out $(TIDY_EXCLUDE),$(sort $(wildcard $(shell git ls-files '*.cpp' '*.cc'))))

# doctest headers exist only after a hotpatch CMake configure (FetchContent):
# hotpatch/build/_deps (CI) or hotpatch/build-local/_deps (local).
DOCTEST_DIR := $(firstword $(sort $(wildcard hotpatch/build*/_deps/doctest-src)))

# zstd is needed by experiments/jfr-gz-writer (already required to build it).
ZSTD_PREFIX  ?= /opt/homebrew/opt/zstd

# PyPI clang-tidy wheels (unlike Homebrew LLVM) don't know the macOS SDK path.
# No-op on Linux (xcrun absent) and for clang-tidy that finds headers natively.
TIDY_SDK := $(shell xcrun -sdk macosx --show-sdk-path 2>/dev/null)

TIDY_INCLUDES := -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) -I$(REPO_ROOT) -I$(REPO_ROOT)/hotpatch
ifneq ($(strip $(TIDY_SDK)),)
TIDY_INCLUDES += -isysroot $(TIDY_SDK)
endif
ifneq ($(strip $(DOCTEST_DIR)),)
TIDY_INCLUDES += -I$(abspath $(DOCTEST_DIR))
endif
ifneq ($(wildcard $(ZSTD_PREFIX)/include/zstd.h),)
TIDY_INCLUDES += -I$(ZSTD_PREFIX)/include
endif

TIDY_JOBS ?= 8

format:
	$(CLANG_FORMAT) -i $(FMT_FILES)

format-check:
	@$(CLANG_FORMAT) --dry-run --Werror $(FMT_FILES) \
	  && echo "PASS: clang-format ($(words $(FMT_FILES)) files)"

tidy:
	@if [ -z "$(strip $(DOCTEST_DIR))" ]; then \
	  echo "error: doctest headers not found - run 'make -C hotpatch all' first"; \
	  echo "       (required to analyse hotpatch/tests translation units)"; \
	  exit 1; \
	fi
	@echo "$(TIDY_FILES)" | tr ' ' '\n' | xargs -P $(TIDY_JOBS) -n 1 \
	  sh -c '"$(CLANG_TIDY)" "$$0" -- -std=c++17 $(TIDY_INCLUDES)' \
	  && echo "PASS: clang-tidy ($(words $(TIDY_FILES)) translation units)"
