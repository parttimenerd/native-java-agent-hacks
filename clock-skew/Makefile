include ../common.mk

TARGET = libclock_skew.dylib

all: $(TARGET) ClockSkewDemo.class

$(TARGET): clock_skew.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ClockSkewDemo.class: ClockSkewDemo.java
	javac ClockSkewDemo.java

test: $(TARGET) ClockSkewDemo.class
	@echo "=== clock-skew test: 10x speed, 5 samples ==="
	java -agentpath:$(CURDIR)/$(TARGET)=10.0 -cp . ClockSkewDemo 2>&1

check: test
	@echo "PASS: clock-skew"

clean:
	rm -f $(TARGET) ClockSkewDemo.class
