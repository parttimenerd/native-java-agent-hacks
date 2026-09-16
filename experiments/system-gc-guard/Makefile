include ../../common.mk

TARGETS = libsystem_gc_guard.$(LIB_EXT)

all: $(TARGETS) Demo.class

libsystem_gc_guard.$(LIB_EXT): system_gc_guard.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libsystem_gc_guard.$(LIB_EXT) Demo.class
	@echo "=== system-gc-guard: SystemGCDCmd::execute vtable patch ==="
	java -agentpath:$(CURDIR)/libsystem_gc_guard.$(LIB_EXT) -cp . Demo 2>&1

check: libsystem_gc_guard.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libsystem_gc_guard.$(LIB_EXT) -cp . Demo > /tmp/sgg_out.txt 2>&1 \
	  || { cat /tmp/sgg_out.txt; echo "FAIL: system-gc-guard (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/sgg_out.txt \
	  && grep -q "blocked explicit GC seq=1 source=AttachAPI" /tmp/sgg_out.txt \
	  && echo "PASS: system-gc-guard" \
	  || { cat /tmp/sgg_out.txt; echo "FAIL: system-gc-guard"; exit 1; }

clean:
	rm -f $(TARGETS) Demo*.class
