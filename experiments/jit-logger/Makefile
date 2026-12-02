include ../../common.mk

TARGETS = libjit_logger.$(LIB_EXT)

all: $(TARGETS) Demo.class

libjit_logger.$(LIB_EXT): jit_logger.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: libjit_logger.$(LIB_EXT) Demo.class
	@echo "=== jit-logger: C2Compiler::compile_method vtable patch ==="
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/libjit_logger.$(LIB_EXT) \
	     -XX:+TieredCompilation -XX:CompileThreshold=100 \
	     -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -Eq 'compile_method patched at slot [0-9]+'; \
	printf '%s\n' "$$output" | grep -Eq '#[0-9]+ +bci=[0-9]+'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]*[1-9][0-9]* compilations observed; patch reverted'

check: test
	@echo "PASS: jit-logger"

clean:
	rm -f $(TARGETS) Demo.class
