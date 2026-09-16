include ../../common.mk

TARGETS = libgc_phase_tracer.dylib

all: $(TARGETS) Demo.class

libgc_phase_tracer.dylib: gc_phase_tracer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libgc_phase_tracer.dylib Demo.class
	@java -XX:+UseG1GC -Xmx128m -agentpath:$(CURDIR)/libgc_phase_tracer.dylib -cp . Demo > /tmp/gc_phase_tracer_out.txt 2>&1 \
	  || { cat /tmp/gc_phase_tracer_out.txt; echo "FAIL: gc-phase-tracer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/gc_phase_tracer_out.txt \
	  && grep -q "GC-PHASE-TRACER" /tmp/gc_phase_tracer_out.txt \
	  && cat /tmp/gc_phase_tracer_out.txt \
	  && echo "PASS: gc-phase-tracer" \
	  || { cat /tmp/gc_phase_tracer_out.txt; echo "FAIL: gc-phase-tracer"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/gc_phase_tracer_out.txt