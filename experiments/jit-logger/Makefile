include ../../common.mk

TARGETS = libjit_logger.dylib

all: $(TARGETS) Demo.class

libjit_logger.dylib: jit_logger.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libjit_logger.dylib Demo.class
	@echo "=== jit-logger: C2Compiler::compile_method vtable patch ==="
	java -agentpath:$(CURDIR)/libjit_logger.dylib \
	     -XX:+TieredCompilation -XX:CompileThreshold=100 \
	     -cp . Demo 2>&1

check: test
	@echo "PASS: jit-logger"

clean:
	rm -f $(TARGETS) Demo.class
