include ../common.mk

TARGET = libgc_toggle.$(LIB_EXT)

all: $(TARGET) GcToggle.class GcToggleOverflow.class

$(TARGET): gc_toggle.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

GcToggle.class: GcToggle.java
	javac $(JAVAC_FLAGS) GcToggle.java

GcToggleOverflow.class: GcToggleOverflow.java GcToggle.class
	javac $(JAVAC_FLAGS) GcToggleOverflow.java

test: $(TARGET) GcToggle.class GcToggleOverflow.class
	@echo "=== gc-toggle smoke test ==="
	java -Xmx2g -Xms64m \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . \
	     GcToggle 2>&1
	@echo "=== gc-toggle overflow-fallback test (suppressed GC must still save OOM) ==="
	java -Xmx96m -Xms16m \
	     -agentpath:$(CURDIR)/$(TARGET)=quiet \
	     -cp . \
	     GcToggleOverflow 2>&1

bench: $(TARGET) GcToggle.class
	@echo "=== gc-toggle benchmark: allocation with GC suppressed ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . \
	     GcToggle 2>&1

check: $(TARGET) GcToggle.class GcToggleOverflow.class
	@set -o pipefail; out=$$(java -Xmx2g -Xms64m \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . GcToggle 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'GC attempts suppressed while disabled: [1-9]' \
	  && printf '%s\n' "$$out" | grep -q 'Done. GC ran successfully' \
	  && printf '%s\n' "$$out" | grep -q 'gc-toggle: [1-9][0-9]* patches reverted' \
	  && [ $$rc -eq 0 ] \
	  || { printf '%s\n' "$$out"; echo "FAIL: gc-toggle smoke"; exit 1; }; \
	out2=$$(java -Xmx96m -Xms16m \
	     -agentpath:$(CURDIR)/$(TARGET)=quiet \
	     -cp . GcToggleOverflow 2>&1); rc2=$$?; \
	printf '%s\n' "$$out2" | grep -qE '^suppressed=[1-9][0-9]* forwarded=[1-9][0-9]* oom=true' \
	  && printf '%s\n' "$$out2" | grep -q 'OVERFLOW-PASS' \
	  && [ $$rc2 -eq 0 ] \
	  && echo "PASS: gc-toggle" \
	  || { printf '%s\n' "$$out2"; echo "FAIL: gc-toggle overflow"; exit 1; }

clean:
	rm -f $(TARGET) GcToggle.class GcToggleOverflow.class
