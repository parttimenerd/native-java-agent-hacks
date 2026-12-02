include ../common.mk

HP_TMP := $(call HP_TMP_ROOT,interrupt-suppressor)
TARGET  = libinterrupt_suppressor.$(LIB_EXT)

all: $(TARGET) InterruptDemo.class

$(TARGET): interrupt_suppressor.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

InterruptDemo.class: InterruptDemo.java
	javac $(JAVAC_FLAGS) InterruptDemo.java

test: $(TARGET) InterruptDemo.class
	@echo "=== interrupt-suppressor: Thread.interrupt() Method* surgery demo ==="
	java -Xint \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . InterruptDemo 2>&1

check: $(TARGET) InterruptDemo.class
	@set -o pipefail; out=$$(java -Xint \
	    -agentpath:$(CURDIR)/$(TARGET) \
	    -cp . InterruptDemo 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'INTERRUPT-SUPPRESSOR-DONE' \
	  && printf '%s\n' "$$out" | grep -q 'interrupt-suppressor: Thread.interrupt() patched' \
	  && printf '%s\n' "$$out" | grep -qE 'interrupt-suppressor: reverted after [1-9][0-9]* interrupt\(\) calls suppressed' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: interrupt-suppressor" \
	  || { printf '%s\n' "$$out"; echo "FAIL: interrupt-suppressor"; exit 1; }

clean:
	rm -f $(TARGET) InterruptDemo.class $(HP_TMP).*
