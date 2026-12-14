include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

LIB = $(BUILD_DIR)/libheap_watermark_hooks.$(LIB_EXT)
# The agent adds the API jar to the boot class path from the directory that
# holds the agent library, so the jar must sit next to $(LIB).
API_JAR = $(BUILD_DIR)/heap-watermark-hooks-api.jar
DEMO_CLASS = target/classes/me/bechberger/agent/Demo.class

all: $(LIB) $(API_JAR) $(DEMO_CLASS)

# Build the API jar via Maven (produces target/heap-watermark-hooks-api-*.jar)
$(API_JAR): pom.xml src/main/java/me/bechberger/agent/HeapWatermark.java | $(BUILD_DIR)
	mvn -q package -DskipTests
	cp target/heap-watermark-hooks-api-*.jar $(API_JAR)
	@echo "Built: $(API_JAR)"

# Compile Demo separately (it depends on the API jar)
$(DEMO_CLASS): $(API_JAR) src/main/java/me/bechberger/agent/Demo.java
	mvn -q compile -DskipTests

$(LIB): heap_watermark_hooks.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

# The demo asserts that hooks at 40 %, 55 % (listener) and 70 % (fullGcFirst)
# fire and that a cancelled hook never does; it prints DEMO-PASS / exits 1.
test: all
	@echo "=== heap-watermark-hooks: Java Runnable callbacks on GC watermarks ==="
	java -agentpath:$(CURDIR)/$(LIB)=verbose \
	     -XX:+UseG1GC -Xmx128m \
	     -cp target/classes \
	     me.bechberger.agent.Demo 2>&1

check: test
	@echo "PASS: heap-watermark-hooks"

clean:
	rm -rf $(BUILD_DIR) heap-watermark-hooks-api.jar
	mvn -q clean 2>/dev/null || true

.PHONY: all test check clean
