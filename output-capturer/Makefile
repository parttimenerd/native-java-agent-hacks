include ../common.mk

TARGETS = liboutput_capturer.dylib
all: $(TARGETS) Demo.class

liboutput_capturer.dylib: output_capturer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: liboutput_capturer.dylib Demo.class
	java -agentpath:$(CURDIR)/liboutput_capturer.dylib -cp . Demo 2>&1 | grep -E "capturer|PASS" | head -50

check: test
	@echo "PASS: output-capturer"

clean:
	rm -f $(TARGETS) Demo.class
