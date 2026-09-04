JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE        = $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I..
LDFLAGS  = -shared -undefined dynamic_lookup

TARGET = libthread_hider.dylib

all: $(TARGET) ThreadHider.class

$(TARGET): thread_hider.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ThreadHider.class: ThreadHider.java
	javac ThreadHider.java

# Hide the main thread and verify it disappears from getAllStackTraces
test: $(TARGET) ThreadHider.class
	@echo "=== Thread-hider test ==="
	java -agentpath:$(PWD)/$(TARGET) -cp . ThreadHider 2>&1

# Auto-hide a thread by name via agent option
hide-main: $(TARGET) ThreadHider.class
	@echo "=== Auto-hide main thread via agent option ==="
	java -agentpath:$(PWD)/$(TARGET)=main -cp . ThreadHider 2>&1

clean:
	rm -f $(TARGET) ThreadHider.class
