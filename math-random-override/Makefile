JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE        = $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM)
LDFLAGS  = -shared -undefined dynamic_lookup

TARGET = libmath_random_override.dylib

all: $(TARGET) MathRandomOverride.class

$(TARGET): math_random_override.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

MathRandomOverride.class: MathRandomOverride.java
	javac MathRandomOverride.java

# Run deterministic demo with default step (0.001)
test: $(TARGET) MathRandomOverride.class
	@echo "=== Math.random() deterministic override test ==="
	java -agentpath:$(PWD)/$(TARGET) -cp . MathRandomOverride 2>&1

# Run with custom step
test-step: $(TARGET) MathRandomOverride.class
	@echo "=== Math.random() with step=0.25 ==="
	java -agentpath:$(PWD)/$(TARGET)=0.25 -cp . MathRandomOverride 2>&1

clean:
	rm -f $(TARGET) MathRandomOverride.class
