include ../common.mk

TARGETS = liboutput_capturer.dylib
all: $(TARGETS) Demo.class

liboutput_capturer.dylib: output_capturer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: liboutput_capturer.dylib Demo.class
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/liboutput_capturer.dylib -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -50; \
	printf '%s\n' "$$output" | grep -q 'output_capturer: loaded'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]+ write calls, [0-9]+ bytes total'; \
	printf '%s\n' "$$output" | grep -q 'PASS: output-capturer demo completed'

check: test
	@echo "PASS: output-capturer"

clean:
	rm -f $(TARGETS) Demo.class
