include ../common.mk

TARGET = libhandshake_watch.$(LIB_EXT)

# JFR must not dump a hotspot-pid-*.jfr recording into the repo cwd — route its
# repository and the recording file into a unique scratch dir per invocation.
HP_TMP := $(call HP_TMP_ROOT,handshake-watch)
JFR_REPO := $(HP_TMP).jfrrepo
JFR_FLAGS = -XX:FlightRecorderOptions=repository=$(JFR_REPO) \
            -XX:StartFlightRecording=duration=3s,filename=$(JFR_REPO)/rec.jfr

all: $(TARGET) HandshakeDemo.class

$(TARGET): handshake_watch.cpp slots.h $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ handshake_watch.cpp
	@echo "Built: $@"

HandshakeDemo.class: HandshakeDemo.java
	javac HandshakeDemo.java

test: $(TARGET) HandshakeDemo.class
	@echo "=== handshake-watch smoke test (JFR drives handshakes) ==="
	@mkdir -p $(JFR_REPO)
	java $(JFR_FLAGS) \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . HandshakeDemo 2>&1

check: $(TARGET) HandshakeDemo.class
	@mkdir -p $(JFR_REPO)
	@set -o pipefail; out=$$(java $(JFR_FLAGS) \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . HandshakeDemo 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'handshake-watch: patched VM_HandshakeAllThreads::doit' \
	  && printf '%s\n' "$$out" | grep -qE '\[handshake-watch\] [0-9]+ all-threads handshakes' \
	  && printf '%s\n' "$$out" | grep -q 'handshake-watch: patches reverted' \
	  && printf '%s\n' "$$out" | grep -q 'HandshakeDemo done' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: handshake-watch" \
	  || { printf '%s\n' "$$out"; echo "FAIL: handshake-watch"; exit 1; }

clean:
	rm -f $(TARGET) HandshakeDemo.class

