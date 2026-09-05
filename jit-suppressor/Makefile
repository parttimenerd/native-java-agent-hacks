include ../common.mk

TARGET = libjit_suppressor.dylib

all: $(TARGET) JitSuppressor.class JitSuppressorDemo.class

$(TARGET): jit_suppressor.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

JitSuppressor.class: JitSuppressor.java
	javac JitSuppressor.java

JitSuppressorDemo.class: JitSuppressorDemo.java JitSuppressor.class
	javac JitSuppressorDemo.java

test: $(TARGET) JitSuppressor.class JitSuppressorDemo.class
	@echo "=== jit-suppressor test ==="
	java -XX:+PrintCompilation \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . JitSuppressorDemo 2>&1

check: test
	@echo "PASS: jit-suppressor"

clean:
	rm -f $(TARGET) JitSuppressor.class JitSuppressorDemo.class
