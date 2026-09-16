include ../../common.mk

TARGETS = libgc_cause_logger.$(LIB_EXT)

all: $(TARGETS) Demo.class

libgc_cause_logger.$(LIB_EXT): gc_cause_logger.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libgc_cause_logger.$(LIB_EXT) Demo.class
	@echo "=== gc-cause-logger: JNI/JVMTI starter ==="
	java -agentpath:$(CURDIR)/libgc_cause_logger.$(LIB_EXT) -cp . Demo 2>&1

check: libgc_cause_logger.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libgc_cause_logger.$(LIB_EXT) -cp . Demo > /tmp/gc_cause_logger_out.txt 2>&1 \
	  || { cat /tmp/gc_cause_logger_out.txt; echo "FAIL: gc-cause-logger (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/gc_cause_logger_out.txt \
	  && grep -q "GC-SUMMARY" /tmp/gc_cause_logger_out.txt \
	  && echo "PASS: gc-cause-logger" \
	  || { cat /tmp/gc_cause_logger_out.txt; echo "FAIL: gc-cause-logger"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class