include ../../common.mk

TARGETS = libthread_dump_to_file_guard.$(LIB_EXT)

all: $(TARGETS) Demo.class

libthread_dump_to_file_guard.$(LIB_EXT): thread_dump_to_file_guard.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libthread_dump_to_file_guard.$(LIB_EXT) Demo.class
	@echo "=== thread-dump-to-file-guard: ThreadDumpToFileDCmd::execute vtable patch ==="
	java -agentpath:$(CURDIR)/libthread_dump_to_file_guard.$(LIB_EXT) -cp . Demo 2>&1

check: libthread_dump_to_file_guard.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libthread_dump_to_file_guard.$(LIB_EXT) -cp . Demo > /tmp/tdfg_out.txt 2>&1 \
	  || { cat /tmp/tdfg_out.txt; echo "FAIL: thread-dump-to-file-guard (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/tdfg_out.txt \
	  && grep -q "blocked Thread.dump_to_file seq=1 source=AttachAPI" /tmp/tdfg_out.txt \
	  && echo "PASS: thread-dump-to-file-guard" \
	  || { cat /tmp/tdfg_out.txt; echo "FAIL: thread-dump-to-file-guard"; exit 1; }

clean:
	rm -f $(TARGETS) Demo*.class