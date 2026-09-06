include ../../common.mk

TARGETS = libthread_dump_spy.dylib

all: $(TARGETS) Demo.class

libthread_dump_spy.dylib: thread_dump_spy.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libthread_dump_spy.dylib Demo.class
	@echo "=== thread-dump-spy: VM_ThreadDump::doit vtable patch ==="
	java -agentpath:$(CURDIR)/libthread_dump_spy.dylib \
	     -cp . Demo 2>&1

check: test
	@echo "PASS: thread-dump-spy"

clean:
	rm -f $(TARGETS) Demo.class
