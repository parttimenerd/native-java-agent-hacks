include ../../common.mk

TARGET = libosr_detector.$(LIB_EXT)

all: $(TARGET) OsrDemo.class

$(TARGET): osr_detector.cpp slots.h $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ osr_detector.cpp
	@echo "Built: $@"

OsrDemo.class: OsrDemo.java
	javac $(JAVAC_FLAGS) OsrDemo.java

test: $(TARGET) OsrDemo.class
	@echo "=== osr-detector smoke test ==="
	java -XX:+TieredCompilation \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . OsrDemo 2>&1

check: $(TARGET) OsrDemo.class
	@set -o pipefail; out=$$(java -XX:+TieredCompilation \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . OsrDemo 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'osr-detector: patched Compiler::compile_method (C1)' \
	  && printf '%s\n' "$$out" | grep -qE '\[osr-detector\] [1-9][0-9]* OSR compilations' \
	  && printf '%s\n' "$$out" | grep -qE 'OSR bci=[0-9]+  C[12]  \S+::\S+' \
	  && printf '%s\n' "$$out" | grep -q 'osr-detector: patches reverted' \
	  && printf '%s\n' "$$out" | grep -q 'OsrDemo done' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: osr-detector" \
	  || { printf '%s\n' "$$out"; echo "FAIL: osr-detector"; exit 1; }

clean:
	rm -f $(TARGET) OsrDemo.class
