include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libmetaspace_grow_shrink_watch.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/MetaspaceGswDemo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): metaspace_grow_shrink_watch.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): MetaspaceGswDemo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) MetaspaceGswDemo.java

test: $(TARGET) $(DEMO_CLASS)
	@echo "=== metaspace-grow-shrink-watch test ==="
	java -XX:MetaspaceSize=8m -XX:MaxMetaspaceSize=512m \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) MetaspaceGswDemo 2>&1

check: $(TARGET) $(DEMO_CLASS)
	@set -o pipefail; set -e; output=$$(java -XX:MetaspaceSize=8m -XX:MaxMetaspaceSize=512m \
	     -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) MetaspaceGswDemo 2>&1); \
	printf '%s\n' "$$output" | grep -q 'MetaspaceGswDemo done' \
	  && printf '%s\n' "$$output" | grep -q 'patched MetaspaceGC::compute_new_size' \
	  && printf '%s\n' "$$output" | grep -qE '\[metaspace-gsw\] [0-9]+ threshold decisions: [0-9]+ grow, [0-9]+ shrink, [0-9]+ steady' \
	  && printf '%s\n' "$$output" | grep -qE '\[metaspace-gsw\] [1-9][0-9]* threshold decisions: [1-9][0-9]* grow' \
	  && printf '%s\n' "$$output" | grep -qE 'capacity_until_GC ranged [0-9]+ \.\. [0-9]+ bytes' \
	  && printf '%s\n' "$$output" | grep -q 'patches reverted' \
	  && echo "PASS: metaspace-grow-shrink-watch" \
	  || { printf '%s\n' "$$output"; echo "FAIL: metaspace-grow-shrink-watch"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
