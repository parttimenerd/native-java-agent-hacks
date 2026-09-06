include ../../common.mk

TARGETS = libclass-spy.dylib
all: $(TARGETS) Demo.class

libclass-spy.dylib: class-spy.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libclass-spy.dylib Demo.class
	java -agentpath:$(CURDIR)/libclass-spy.dylib -cp . Demo 2>&1

check: test
	@echo "PASS: class-spy"

clean:
	rm -f $(TARGETS) Demo.class *.o
