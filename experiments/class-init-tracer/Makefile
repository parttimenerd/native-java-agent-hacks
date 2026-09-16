include ../../common.mk

TARGETS = libclass_init_tracer.$(LIB_EXT)

all: $(TARGETS) Demo.class

libclass_init_tracer.$(LIB_EXT): class_init_tracer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libclass_init_tracer.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libclass_init_tracer.$(LIB_EXT) -cp . Demo > /tmp/class_init_tracer_out.txt 2>&1 \
	  || { cat /tmp/class_init_tracer_out.txt; echo "FAIL: class-init-tracer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/class_init_tracer_out.txt \
	  && grep -q "CLASS-INIT-TRACER" /tmp/class_init_tracer_out.txt \
	  && grep -q "mode=observe-only" /tmp/class_init_tracer_out.txt \
	  && cat /tmp/class_init_tracer_out.txt \
	  && echo "PASS: class-init-tracer" \
	  || { cat /tmp/class_init_tracer_out.txt; echo "FAIL: class-init-tracer"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/class_init_tracer_out.txt