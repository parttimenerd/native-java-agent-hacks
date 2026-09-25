include ../common.mk
LDFLAGS += -lz

TARGET     = libtty_hijack.dylib
TARGET_WS  = libtty_hijack_ws.dylib
TARGET_JFR = libtty_hijack_jfr.dylib
EVENTS_JAR = tty-hijack-jfr-events.jar

all: $(TARGET) $(TARGET_WS) $(TARGET_JFR) $(EVENTS_JAR) Test.class

$(TARGET): tty_hijack.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ tty_hijack.cpp
	@echo "Built: $@"

$(TARGET_WS): tty_hijack_ws.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -framework CoreFoundation -o $@ tty_hijack_ws.cpp
	@echo "Built: $@"

$(TARGET_JFR): tty_hijack_jfr.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ tty_hijack_jfr.cpp
	@echo "Built: $@"

TtyLogEvent.class: TtyLogEvent.java
	javac TtyLogEvent.java

$(EVENTS_JAR): TtyLogEvent.class
	jar cf $@ TtyLogEvent.class
	@echo "Built: $@"

Test.class: Test.java
	javac Test.java

test: $(TARGET) Test.class
	java -agentpath:$(CURDIR)/$(TARGET)=quiet \
	     -XX:+PrintCompilation \
	     -Xlog:disable \
	     -cp . Test 2>&1; \
	ls -lh tty_hijack_*.log.gz 2>/dev/null && \
	  echo "--- first 10 lines of captured log ---" && \
	  gunzip -c tty_hijack_*.log.gz | head -10 || true

test-ws: $(TARGET_WS) Test.class
	java -agentpath:$(CURDIR)/$(TARGET_WS)=quiet \
	     -XX:+PrintCompilation \
	     -Xlog:disable \
	     -cp . Test 2>&1; \
	ls -lh tty_hijack_ws_*.log.gz 2>/dev/null && \
	  echo "--- first 10 lines via WS agent ---" && \
	  gunzip -c tty_hijack_ws_*.log.gz | head -10 || true

test-quiet: $(TARGET) Test.class
	java -agentpath:$(CURDIR)/$(TARGET)=quiet \
	     -XX:+PrintCompilation \
	     -Xlog:disable \
	     -cp . Test 2>&1

demo-ws: $(TARGET_WS) TtyDemo.class
	java -agentpath:$(CURDIR)/$(TARGET_WS) \
	     -XX:+PrintCompilation \
	     -Xlog:gc:stderr \
	     -cp . TtyDemo

TtyDemo.class: TtyDemo.java
	javac TtyDemo.java

test-jfr: $(TARGET_JFR) $(EVENTS_JAR) Test.class
	@rm -f tty_jfr_test.jfr
	java -agentpath:$(CURDIR)/$(TARGET_JFR)=quiet \
	     -XX:StartFlightRecording=filename=$(CURDIR)/tty_jfr_test.jfr,dumponexit=true \
	     -XX:+PrintCompilation \
	     -Xlog:disable \
	     -cp . Test 2>&1
	@echo "--- JFR events (me.bechberger.TtyLog) ---"
	jfr print --events me.bechberger.TtyLog tty_jfr_test.jfr | head -30

check: $(TARGET) Test.class
	@rm -f tty_hijack_*.log.gz
	@java -agentpath:$(CURDIR)/$(TARGET)=quiet \
	     -XX:+PrintCompilation -Xlog:disable -cp . Test >/dev/null 2>&1 || true
	@gz=$$(ls -t tty_hijack_*.log.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] || { echo "FAIL: tty-hijack (no gz written)"; exit 1; }; \
	 bytes=$$(gunzip -c "$$gz" | wc -c | tr -d ' '); \
	 lines=$$(gunzip -c "$$gz" | grep -c '::'); \
	 [ "$$bytes" -gt 0 ] && [ "$$lines" -gt 0 ] \
	   && echo "PASS: tty-hijack ($$gz: $$bytes bytes, $$lines compile lines captured)" \
	   || { echo "FAIL: tty-hijack (captured $$bytes bytes, $$lines compile lines)"; exit 1; }

clean:
	rm -f $(TARGET) $(TARGET_WS) $(TARGET_JFR) $(EVENTS_JAR) \
	      TtyLogEvent.class Test.class TtyDemo.class \
	      tty_hijack_*.log.gz tty_hijack_ws_*.log.gz tty_jfr_test.jfr \
	      hs_err_pid*.log *.jfr
