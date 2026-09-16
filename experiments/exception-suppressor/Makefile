include ../../common.mk

TARGETS = libexception_suppressor.$(LIB_EXT)

all: $(TARGETS) Demo.class

libexception_suppressor.$(LIB_EXT): exception_suppressor.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libexception_suppressor.$(LIB_EXT) Demo.class
	@echo "=== exception-suppressor: AsyncExceptionHandshake::do_thread vtable patch ==="
	java -agentpath:$(CURDIR)/libexception_suppressor.$(LIB_EXT) -cp . Demo 2>&1

check: test
	@echo "PASS: exception-suppressor"

clean:
	rm -f $(TARGETS) Demo.class
