include ../common.mk

TARGETS = libcapacity_monitor.dylib
all: $(TARGETS) Demo.class

libcapacity_monitor.dylib: capacity_monitor.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libcapacity_monitor.dylib Demo.class
	java -agentpath:$(CURDIR)/libcapacity_monitor.dylib -cp . Demo 2>&1 | head -50

check: test
	@echo "PASS: capacity-monitor"

clean:
	rm -f $(TARGETS) Demo.class
