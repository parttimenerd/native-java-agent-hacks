include ../../common.mk

TARGETS = libthread_dump_annotator.$(LIB_EXT)

all: $(TARGETS) Demo.class

libthread_dump_annotator.$(LIB_EXT): thread_dump_annotator.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libthread_dump_annotator.$(LIB_EXT) Demo.class
	@echo "=== thread-dump-annotator: ThreadDumpDCmd::execute vtable patch ==="
	java -agentpath:$(CURDIR)/libthread_dump_annotator.$(LIB_EXT)=ctx=checkout-service -cp . Demo 2>&1

check: libthread_dump_annotator.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libthread_dump_annotator.$(LIB_EXT)=ctx=checkout-service -cp . Demo > /tmp/tda_out.txt 2>&1 \
	  || { cat /tmp/tda_out.txt; echo "FAIL: thread-dump-annotator (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/tda_out.txt \
	  && grep -q "thread dump requested seq=1 source=AttachAPI" /tmp/tda_out.txt \
	  && grep -q "ctx=checkout-service" /tmp/tda_out.txt \
	  && echo "PASS: thread-dump-annotator" \
	  || { cat /tmp/tda_out.txt; echo "FAIL: thread-dump-annotator"; exit 1; }

clean:
	rm -f $(TARGETS) Demo*.class