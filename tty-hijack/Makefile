JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE          = $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I..
LDFLAGS  = -shared -undefined dynamic_lookup -lz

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

clean:
	rm -f $(TARGET) $(TARGET_WS) Test.class tty_hijack_*.log.gz tty_hijack_ws_*.log.gz

# gz-file variant: run, check gz written and non-empty
test: $(TARGET) Test.class
	java -agentpath:$(PWD)/$(TARGET)=quiet \
	     -XX:+PrintCompilation \
	     -Xlog:disable \
	     -cp . Test 2>&1; \
	ls -lh tty_hijack_*.log.gz 2>/dev/null && \
	  echo "--- first 10 lines of captured log ---" && \
	  gunzip -c tty_hijack_*.log.gz | head -10 || true

# WebSocket variant: run the demo, then verify gz was written
test-ws: $(TARGET_WS) Test.class
	java -agentpath:$(PWD)/$(TARGET_WS)=quiet \
	     -XX:+PrintCompilation \
	     -Xlog:disable \
	     -cp . Test 2>&1; \
	ls -lh tty_hijack_ws_*.log.gz 2>/dev/null && \
	  echo "--- first 10 lines via WS agent ---" && \
	  gunzip -c tty_hijack_ws_*.log.gz | head -10 || true

# Quiet mode: no stderr prefix, still writes .gz
test-quiet: $(TARGET) Test.class
	java -agentpath:$(PWD)/$(TARGET)=quiet \
	     -XX:+PrintCompilation \
	     -Xlog:disable \
	     -cp . Test 2>&1

# Interactive demo: open http://localhost:7655 while this runs
demo-ws: $(TARGET_WS) TtyDemo.class
	java -agentpath:$(PWD)/$(TARGET_WS) \
	     -XX:+PrintCompilation \
	     -Xlog:gc:stderr \
	     -cp . TtyDemo

TtyDemo.class: TtyDemo.java
	javac TtyDemo.java
