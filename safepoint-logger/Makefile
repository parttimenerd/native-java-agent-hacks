include ../common.mk

TARGET = libsafepoint_logger.dylib

all: $(TARGET) SafepointLoggerDemo.class

$(TARGET): safepoint_logger.cpp ../hotpatch/hotpatch.h ../hotpatch/slot_descriptors.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

SafepointLoggerDemo.class: SafepointLoggerDemo.java
	javac SafepointLoggerDemo.java

test: $(TARGET) SafepointLoggerDemo.class
	@echo "=== safepoint-logger test ==="
	java -Xmx128m -Xms32m \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . SafepointLoggerDemo 2>&1

check: test
	@echo "PASS: safepoint-logger"

clean:
	rm -f $(TARGET) SafepointLoggerDemo.class
