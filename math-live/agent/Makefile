JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE          = $(JAVA_HOME)/include

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
    JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin
    LIB_FLAGS            = -shared -undefined dynamic_lookup
    TARGET               = libmath_live.dylib
else
    JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/linux
    LIB_FLAGS            = -shared -fPIC
    TARGET               = libmath_live.so
endif

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I../..
LDFLAGS  = $(LIB_FLAGS)

all: $(TARGET)

$(TARGET): math_live_agent.cpp ../../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ math_live_agent.cpp
	@echo "Built: $@"

clean:
	rm -f $(TARGET)
