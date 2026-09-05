include ../common.mk

TARGET = libthread_hider.dylib

all: $(TARGET) ThreadHider.class

$(TARGET): thread_hider.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ThreadHider.class: ThreadHider.java
	javac ThreadHider.java

test: $(TARGET) ThreadHider.class
	@echo "=== Thread-hider test ==="
	java -agentpath:$(CURDIR)/$(TARGET) -cp . ThreadHider 2>&1

hide-main: $(TARGET) ThreadHider.class
	@echo "=== Auto-hide main thread via agent option ==="
	java -agentpath:$(CURDIR)/$(TARGET)=main -cp . ThreadHider 2>&1

check: test
	@echo "PASS: thread-hider"

clean:
	rm -f $(TARGET) ThreadHider.class
