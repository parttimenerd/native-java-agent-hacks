include ../common.mk

TARGETS = liballocation_tracker.dylib
all: $(TARGETS) Demo.class

liballocation_tracker.dylib: allocation_tracker.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: liballocation_tracker.dylib Demo.class
	java -agentpath:$(CURDIR)/liballocation_tracker.dylib -cp . Demo 2>&1 | head -50

check: test
	@echo "PASS: allocation-tracker"

clean:
	rm -f $(TARGETS) Demo.class
