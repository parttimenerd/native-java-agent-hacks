include ../../common.mk

TARGETS = libbarrier-spy.dylib
all: $(TARGETS) Demo.class

libbarrier-spy.dylib: barrier-spy.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libbarrier-spy.dylib Demo.class
	java -agentpath:$(CURDIR)/libbarrier-spy.dylib -cp . Demo 2>&1

check: test
	@echo "PASS: barrier-spy"

clean:
	rm -f $(TARGETS) Demo.class *.o
