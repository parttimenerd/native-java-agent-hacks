JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE          = $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I..
LDFLAGS  = -shared -undefined dynamic_lookup

TARGET = libthread_namer.dylib

all: $(TARGET) ThreadNamer.class

$(TARGET): thread_namer.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ThreadNamer.class: ThreadNamer.java
	javac ThreadNamer.java

test: $(TARGET) ThreadNamer.class
	@echo "=== thread_namer smoke test ==="
	java -agentpath:$(PWD)/$(TARGET) -cp . ThreadNamer 2>&1 | head -30

clean:
	rm -f $(TARGET) ThreadNamer.class
