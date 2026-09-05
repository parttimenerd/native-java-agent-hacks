include ../common.mk
LDFLAGS += -lz

TARGET    = libtty_hijack.dylib
TARGET_WS = libtty_hijack_ws.dylib

all: $(TARGET) $(TARGET_WS) Test.class

$(TARGET): tty_hijack.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ tty_hijack.cpp
	@echo "Built: $@"

$(TARGET_WS): tty_hijack_ws.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -framework CoreFoundation -o $@ tty_hijack_ws.cpp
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

check: test
	@echo "PASS: tty-hijack"

clean:
	rm -f $(TARGET) $(TARGET_WS) Test.class TtyDemo.class tty_hijack_*.log.gz tty_hijack_ws_*.log.gz
