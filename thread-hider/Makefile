include ../common.mk

TARGET = libthread_hider.$(LIB_EXT)

all: $(TARGET) ThreadHider.class

$(TARGET): thread_hider.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ThreadHider.class: ThreadHider.java
	javac $(JAVAC_FLAGS) ThreadHider.java

test: $(TARGET) ThreadHider.class
	@echo "=== Thread-hider test ==="
	java -agentpath:$(CURDIR)/$(TARGET) -cp . ThreadHider 2>&1

hide-main: $(TARGET) ThreadHider.class
	@echo "=== Auto-hide main thread via agent option ==="
	java -agentpath:$(CURDIR)/$(TARGET)=main -cp . ThreadHider 2>&1

check: $(TARGET) ThreadHider.class
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/$(TARGET) -cp . ThreadHider 2>&1); \
	printf '%s\n' "$$output" | grep -q 'isHidden() = true' \
	  && printf '%s\n' "$$output" | grep -q 'main thread in getAllStackTraces: false' \
	  && printf '%s\n' "$$output" | grep -q 'main thread in getAllStackTraces: true' \
	  && printf '%s\n' "$$output" | grep -q '=== Done ===' \
	  && printf '%s\n' "$$output" | grep -q 'vtable(s) restored' \
	  && echo "PASS: thread-hider" \
	  || { printf '%s\n' "$$output"; echo "FAIL: thread-hider"; exit 1; }

clean:
	rm -f $(TARGET) ThreadHider.class
