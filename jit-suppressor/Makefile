include ../common.mk

TARGET = libjit_suppressor.$(LIB_EXT)

all: $(TARGET) JitSuppressor.class JitSuppressorDemo.class

$(TARGET): jit_suppressor.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

JitSuppressor.class: JitSuppressor.java
	javac $(JAVAC_FLAGS) JitSuppressor.java

JitSuppressorDemo.class: JitSuppressorDemo.java JitSuppressor.class
	javac $(JAVAC_FLAGS) JitSuppressorDemo.java

test: check

check: $(TARGET) JitSuppressor.class JitSuppressorDemo.class
	@set -o pipefail; set -e; output=$$(java -XX:+PrintCompilation \
	     -agentpath:$(CURDIR)/$(TARGET) -cp . JitSuppressorDemo 2>&1); \
	printf '%s\n' "$$output" | grep -q 'suppressed: true' \
	  && printf '%s\n' "$$output" | grep -q 're-allowed: true' \
	  && printf '%s\n' "$$output" | grep -q 'JitSuppressorDemo done' \
	  && printf '%s\n' "$$output" | grep -qE 'VM shutting down \([1-9][0-9]* method\(s\) marked not-compilable\)' \
	  && echo "PASS: jit-suppressor" \
	  || { printf '%s\n' "$$output"; echo "FAIL: jit-suppressor"; exit 1; }

clean:
	rm -f $(TARGET) JitSuppressor.class JitSuppressorDemo.class
