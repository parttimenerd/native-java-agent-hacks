include ../common.mk
# math-random-override doesn't use hotpatch.h or -I.., so trim CXXFLAGS
CXXFLAGS := -std=c++17 -O1 -fPIC -Wall \
            -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM)

TARGET = libmath_random_override.dylib

all: $(TARGET) MathRandomOverride.class

$(TARGET): math_random_override.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

MathRandomOverride.class: MathRandomOverride.java
	javac MathRandomOverride.java

test: $(TARGET) MathRandomOverride.class
	@echo "=== Math.random() deterministic override test ==="
	java -agentpath:$(CURDIR)/$(TARGET) -cp . MathRandomOverride 2>&1

test-step: $(TARGET) MathRandomOverride.class
	@echo "=== Math.random() with step=0.25 ==="
	java -agentpath:$(CURDIR)/$(TARGET)=0.25 -cp . MathRandomOverride 2>&1

check: test
	@echo "PASS: math-random-override"

clean:
	rm -f $(TARGET) MathRandomOverride.class
