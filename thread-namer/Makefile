include ../common.mk

TARGET = libthread_namer.dylib

all: $(TARGET) ThreadNamer.class

$(TARGET): thread_namer.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ThreadNamer.class: ThreadNamer.java
	javac ThreadNamer.java

test: $(TARGET) ThreadNamer.class
	@echo "=== thread-namer smoke test ==="
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/$(TARGET) -cp . ThreadNamer 2>&1); \
	printf '%s\n' "$$output" | head -30; \
	printf '%s\n' "$$output" | grep -q 'patched'; \
	printf '%s\n' "$$output" | grep -E 'restored on VMDeath'; \
	printf '%s\n' "$$output" | grep -qE 'thread-namer: [1-9][0-9]* instance vtable\(s\) restored on VMDeath' \
	  || { echo 'FAIL: no VMDeath restore marker'; exit 1; }

check: test
	@echo "PASS: thread-namer"

clean:
	rm -f $(TARGET) ThreadNamer.class
