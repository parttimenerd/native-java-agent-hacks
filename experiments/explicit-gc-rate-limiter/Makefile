include ../../common.mk

TARGETS = libexplicit_gc_rate_limiter.dylib

all: $(TARGETS) Demo.class

libexplicit_gc_rate_limiter.dylib: explicit_gc_rate_limiter.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libexplicit_gc_rate_limiter.dylib Demo.class
	@echo "=== explicit-gc-rate-limiter: SystemGCDCmd::execute token bucket ==="
	java -agentpath:$(CURDIR)/libexplicit_gc_rate_limiter.dylib=cooldown_ms=4000 -cp . Demo 2>&1

check: libexplicit_gc_rate_limiter.dylib Demo.class
	@java -agentpath:$(CURDIR)/libexplicit_gc_rate_limiter.dylib=cooldown_ms=4000 -cp . Demo > /tmp/egcrl_out.txt 2>&1 \
	  || { cat /tmp/egcrl_out.txt; echo "FAIL: explicit-gc-rate-limiter (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/egcrl_out.txt \
	  && grep -q "RATE-LIMITER allowed=" /tmp/egcrl_out.txt \
	  && echo "PASS: explicit-gc-rate-limiter" \
	  || { cat /tmp/egcrl_out.txt; echo "FAIL: explicit-gc-rate-limiter"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class