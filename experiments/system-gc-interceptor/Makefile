include ../../common.mk

TARGETS = libsystem_gc_interceptor.dylib

all: $(TARGETS) Demo.class

libsystem_gc_interceptor.dylib: system_gc_interceptor.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libsystem_gc_interceptor.dylib Demo.class
	@echo "=== system-gc-interceptor: Method* entry patch on System.gc / Runtime.gc ==="
	java -Xint -agentpath:$(CURDIR)/libsystem_gc_interceptor.dylib -cp . Demo 2>&1

check: libsystem_gc_interceptor.dylib Demo.class
	@java -Xint -agentpath:$(CURDIR)/libsystem_gc_interceptor.dylib -cp . Demo > /tmp/sgi_out.txt 2>&1 \
	  || { cat /tmp/sgi_out.txt; echo "FAIL: system-gc-interceptor (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/sgi_out.txt \
	  && grep -q "SYSTEM-GC-INTERCEPTOR systemCalls=1 runtimeCalls=1" /tmp/sgi_out.txt \
	  && echo "PASS: system-gc-interceptor" \
	  || { cat /tmp/sgi_out.txt; echo "FAIL: system-gc-interceptor"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class