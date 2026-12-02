include ../common.mk

TARGET = libthread_namer.$(LIB_EXT)

all: $(TARGET) ThreadNamer.class

$(TARGET): thread_namer.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ThreadNamer.class: ThreadNamer.java
	javac $(JAVAC_FLAGS) ThreadNamer.java

test: $(TARGET) ThreadNamer.class
	@echo "=== thread-namer smoke test ==="
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/$(TARGET) -cp . ThreadNamer 2>&1); \
	printf '%s\n' "$$output" | head -30; \
	printf '%s\n' "$$output" | grep -q 'patched'; \
	printf '%s\n' "$$output" | grep -E 'restored.*dead-thread'; \
	printf '%s\n' "$$output" | grep -qE 'thread-namer: [0-9]+ instance vtable\(s\) restored' \
	  || { echo 'FAIL: no VMDeath restore marker'; exit 1; }

check: test
	@echo "PASS: thread-namer"

clean:
	rm -f $(TARGET) ThreadNamer.class
