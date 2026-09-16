include ../../common.mk

TARGETS = libredefine_watcher.dylib

all: $(TARGETS) Demo.class

libredefine_watcher.dylib: redefine_watcher.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libredefine_watcher.dylib Demo.class
	@echo "=== redefine-watcher: policy sentinel starter ==="
	java -agentpath:$(CURDIR)/libredefine_watcher.dylib -cp . Demo 2>&1

check: libredefine_watcher.dylib Demo.class
	@java -agentpath:$(CURDIR)/libredefine_watcher.dylib -cp . Demo > /tmp/redefine_watcher_out.txt 2>&1 \
	  || { cat /tmp/redefine_watcher_out.txt; echo "FAIL: redefine-watcher (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/redefine_watcher_out.txt \
	  && grep -q "WATCHER-SUMMARY" /tmp/redefine_watcher_out.txt \
	  && echo "PASS: redefine-watcher" \
	  || { cat /tmp/redefine_watcher_out.txt; echo "FAIL: redefine-watcher"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class