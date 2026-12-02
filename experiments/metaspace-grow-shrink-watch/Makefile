include ../../common.mk

TARGET = libmetaspace_grow_shrink_watch.$(LIB_EXT)

all: $(TARGET) MetaspaceGswDemo.class

$(TARGET): metaspace_grow_shrink_watch.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

MetaspaceGswDemo.class: MetaspaceGswDemo.java
	javac $(JAVAC_FLAGS) MetaspaceGswDemo.java

test: $(TARGET) MetaspaceGswDemo.class
	@echo "=== metaspace-grow-shrink-watch test ==="
	java -XX:MetaspaceSize=8m -XX:MaxMetaspaceSize=512m \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . MetaspaceGswDemo 2>&1

check: $(TARGET) MetaspaceGswDemo.class
	@set -o pipefail; set -e; output=$$(java -XX:MetaspaceSize=8m -XX:MaxMetaspaceSize=512m \
	     -agentpath:$(CURDIR)/$(TARGET) -cp . MetaspaceGswDemo 2>&1); \
	printf '%s\n' "$$output" | grep -q 'MetaspaceGswDemo done' \
	  && printf '%s\n' "$$output" | grep -q 'patched MetaspaceGC::compute_new_size' \
	  && printf '%s\n' "$$output" | grep -qE '\[metaspace-gsw\] [0-9]+ threshold decisions: [0-9]+ grow, [0-9]+ shrink, [0-9]+ steady' \
	  && printf '%s\n' "$$output" | grep -qE '\[metaspace-gsw\] [1-9][0-9]* threshold decisions: [1-9][0-9]* grow' \
	  && printf '%s\n' "$$output" | grep -qE 'capacity_until_GC ranged [0-9]+ \.\. [0-9]+ bytes' \
	  && printf '%s\n' "$$output" | grep -q 'patches reverted' \
	  && echo "PASS: metaspace-grow-shrink-watch" \
	  || { printf '%s\n' "$$output"; echo "FAIL: metaspace-grow-shrink-watch"; exit 1; }

clean:
	rm -f $(TARGET) MetaspaceGswDemo.class
