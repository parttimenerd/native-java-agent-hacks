include ../../common.mk

TARGETS = libexception_suppressor.$(LIB_EXT) libinjector.$(LIB_EXT)

all: $(TARGETS) Demo.class

libexception_suppressor.$(LIB_EXT): exception_suppressor.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

libinjector.$(LIB_EXT): injector.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: $(TARGETS) Demo.class
	@echo "=== exception-suppressor: AsyncExceptionHandshake::do_thread vtable patch ==="
	@java \
	  -agentpath:$(CURDIR)/libexception_suppressor.$(LIB_EXT) \
	  -agentpath:$(CURDIR)/libinjector.$(LIB_EXT) \
	  -cp . Demo 2>&1 | tee /tmp/exception_suppressor_out.txt
	@grep -q "DEMO-PASS" /tmp/exception_suppressor_out.txt \
	  || { echo "FAIL: exception-suppressor"; exit 1; }

check: test
	@echo "PASS: exception-suppressor"

clean:
	rm -f $(TARGETS) Demo.class /tmp/exception_suppressor_out.txt
