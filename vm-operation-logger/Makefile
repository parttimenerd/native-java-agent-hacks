include ../common.mk

TARGETS = libvm_operation_logger.dylib
all: $(TARGETS) Demo.class

libvm_operation_logger.dylib: vm_operation_logger.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libvm_operation_logger.dylib Demo.class
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/libvm_operation_logger.dylib -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -q 'patched VM_Operation::name()'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]+ VM operations executed'; \
	printf '%s\n' "$$output" | grep -q 'breakdown by type:'; \
	printf '%s\n' "$$output" | grep -q 'PASS: vm-operation-logger demo completed'

check: test
	@echo "PASS: vm-operation-logger"

clean:
	rm -f $(TARGETS) Demo.class
