include ../../common.mk

TARGETS = libhandshake-spy.dylib
all: $(TARGETS) Demo.class

libhandshake-spy.dylib: handshake-spy.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libhandshake-spy.dylib Demo.class
	java -agentpath:$(CURDIR)/libhandshake-spy.dylib -cp . Demo 2>&1

check: test
	@echo "PASS: handshake-spy"

clean:
	rm -f $(TARGETS) Demo.class *.o
