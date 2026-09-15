AGENTS = gc-toggle thread-hider thread-namer math-random-override tty-hijack npe-stub gc-disabler hotpatch clock-skew safepoint-logger jit-suppressor heap-watermark-hooks \
	experiments/suspend-immunity experiments/intrinsic-killer experiments/thread-dump-annotator experiments/system-gc-guard \
	experiments/exception-suppressor experiments/jit-logger experiments/thread-dump-spy experiments/heap-watermark-cmd \
	experiments/jfr-throttle-override experiments/heap-dump-hijack experiments/memory-pool-faker

.PHONY: all build test check clean $(AGENTS)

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
gc-toggle thread-hider thread-namer math-random-override tty-hijack npe-stub gc-disabler hotpatch clock-skew safepoint-logger jit-suppressor heap-watermark-hooks:
	$(MAKE) -C $@ all
	$(MAKE) -C $@ test
