include ../../common.mk

TARGETS = libsuspend_immunity.$(LIB_EXT)

all: $(TARGETS) Demo.class

libsuspend_immunity.$(LIB_EXT): suspend_immunity.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libsuspend_immunity.$(LIB_EXT) Demo.class
	@echo "=== suspend-immunity: SuspendThreadHandshake::do_thread vtable patch ==="
	java -agentpath:$(CURDIR)/libsuspend_immunity.$(LIB_EXT) -cp . Demo 2>&1

check: libsuspend_immunity.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libsuspend_immunity.$(LIB_EXT) -cp . Demo 2>&1 \
	  | tee /tmp/suspend_immunity_out.txt | grep -q "DEMO-PASS" \
	  && grep -q "dropped SuspendThreadHandshake" /tmp/suspend_immunity_out.txt \
	  && echo "PASS: suspend-immunity" \
	  || { echo "FAIL: suspend-immunity"; exit 1; }

clean:
	rm -f $(TARGETS) Demo*.class
