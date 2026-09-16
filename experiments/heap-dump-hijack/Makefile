include ../../common.mk

TARGETS = libheap_dump_hijack.$(LIB_EXT)

all: $(TARGETS) Demo.class

libheap_dump_hijack.$(LIB_EXT): heap_dump_hijack.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libheap_dump_hijack.$(LIB_EXT) Demo.class
	@echo "=== heap-dump-hijack: HeapDumpDCmd::execute vtable patch ==="
	@echo "Starting JVM with agent, then triggering heap dump via jcmd..."
	java -agentpath:$(CURDIR)/libheap_dump_hijack.$(LIB_EXT) -cp . Demo 2>&1

check: test
	@echo "PASS: heap-dump-hijack"

clean:
	rm -f $(TARGETS) Demo.class
