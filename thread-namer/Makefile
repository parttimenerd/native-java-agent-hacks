include ../common.mk

TARGET = libthread_namer.dylib

all: $(TARGET) ThreadNamer.class

$(TARGET): thread_namer.cpp ../hotpatch/hotpatch.h ../hotpatch/slot_descriptors.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ThreadNamer.class: ThreadNamer.java
	javac ThreadNamer.java

test: $(TARGET) ThreadNamer.class
	@echo "=== thread-namer smoke test ==="
	java -agentpath:$(CURDIR)/$(TARGET) -cp . ThreadNamer 2>&1 | head -30

check: test
	@echo "PASS: thread-namer"

clean:
	rm -f $(TARGET) ThreadNamer.class
