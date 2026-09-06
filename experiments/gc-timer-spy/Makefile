include ../../common.mk

TARGETS = libgc-timer-spy.dylib
all: $(TARGETS) Demo.class

libgc-timer-spy.dylib: gc-timer-spy.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libgc-timer-spy.dylib Demo.class
	java -agentpath:$(CURDIR)/libgc-timer-spy.dylib -cp . Demo 2>&1

check: test
	@echo "PASS: gc-timer-spy"

clean:
	rm -f $(TARGETS) Demo.class *.o
