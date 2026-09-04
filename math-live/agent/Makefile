JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE          = $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I../..
LDFLAGS  = -shared -undefined dynamic_lookup

TARGET = libmath_live.dylib

all: $(TARGET)

$(TARGET): math_live_agent.cpp ../../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ math_live_agent.cpp
	@echo "Built: $@"

clean:
	rm -f $(TARGET)
