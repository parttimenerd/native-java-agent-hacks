include ../../common.mk

TARGETS = libdCmd-spy.dylib
all: $(TARGETS) Demo.class

libdCmd-spy.dylib: dCmd-spy.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libdCmd-spy.dylib Demo.class
	java -agentpath:$(CURDIR)/libdCmd-spy.dylib -cp . Demo 2>&1

check: test
	@echo "PASS: dCmd-spy"

clean:
	rm -f $(TARGETS) Demo.class *.o
