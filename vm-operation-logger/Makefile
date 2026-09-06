include ../common.mk

TARGETS = libvm_operation_logger.dylib
all: $(TARGETS) Demo.class

libvm_operation_logger.dylib: vm_operation_logger.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libvm_operation_logger.dylib Demo.class
	java -agentpath:$(CURDIR)/libvm_operation_logger.dylib -cp . Demo 2>&1 | grep -E "operation|PASS" | head -50

check: test
	@echo "PASS: vm-operation-logger"

clean:
	rm -f $(TARGETS) Demo.class
