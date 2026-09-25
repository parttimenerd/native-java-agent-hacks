include ../common.mk

TARGET = libthread_hider.dylib

all: $(TARGET) ThreadHider.class

$(TARGET): thread_hider.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ThreadHider.class: ThreadHider.java
	javac ThreadHider.java

test: $(TARGET) ThreadHider.class
	@echo "=== Thread-hider test ==="
	java -agentpath:$(CURDIR)/$(TARGET) -cp . ThreadHider 2>&1

hide-main: $(TARGET) ThreadHider.class
	@echo "=== Auto-hide main thread via agent option ==="
	java -agentpath:$(CURDIR)/$(TARGET)=main -cp . ThreadHider 2>&1

check: $(TARGET) ThreadHider.class
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/$(TARGET) -cp . ThreadHider 2>&1); \
	printf '%s\n' "$$output" | grep -q 'isHidden() = true' \
	  && printf '%s\n' "$$output" | grep -q 'main thread in getAllStackTraces: false' \
	  && printf '%s\n' "$$output" | grep -q 'main thread in getAllStackTraces: true' \
	  && printf '%s\n' "$$output" | grep -q '=== Done ===' \
	  && printf '%s\n' "$$output" | grep -q 'VMDeath — all vtables restored' \
	  && echo "PASS: thread-hider" \
	  || { printf '%s\n' "$$output"; echo "FAIL: thread-hider"; exit 1; }

clean:
	rm -f $(TARGET) ThreadHider.class
