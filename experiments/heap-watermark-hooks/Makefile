include ../../common.mk

TARGETS = libheap_watermark_hooks.$(LIB_EXT)
API_JAR = heap-watermark-hooks-api.jar
DEMO_CLASS = target/classes/me/bechberger/agent/Demo.class

all: $(TARGETS) $(API_JAR) $(DEMO_CLASS)

# Build the API jar via Maven (produces target/heap-watermark-hooks-api-*.jar)
$(API_JAR): pom.xml src/main/java/me/bechberger/agent/HeapWatermark.java
	mvn -q package -DskipTests
	cp target/heap-watermark-hooks-api-*.jar $(API_JAR)
	@echo "Built: $(API_JAR)"

# Compile Demo separately (it depends on the API jar)
$(DEMO_CLASS): $(API_JAR) src/main/java/me/bechberger/agent/Demo.java
	mvn -q compile -DskipTests

libheap_watermark_hooks.$(LIB_EXT): heap_watermark_hooks.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

test: $(TARGETS) $(API_JAR) $(DEMO_CLASS)
	@echo "=== heap-watermark-hooks: Java Runnable callbacks on GC watermarks ==="
	java -agentpath:$(CURDIR)/libheap_watermark_hooks.$(LIB_EXT)=verbose \
	     -XX:+UseG1GC -Xmx128m \
	     -cp target/classes:$(API_JAR) \
	     me.bechberger.agent.Demo 2>&1

check: test
	@echo "PASS: heap-watermark-hooks"

clean:
	rm -f $(TARGETS) $(API_JAR)
	mvn -q clean 2>/dev/null || true
