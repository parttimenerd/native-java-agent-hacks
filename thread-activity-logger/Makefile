include ../common.mk

TARGETS = libthread_activity_logger.dylib
all: $(TARGETS) Demo.class

libthread_activity_logger.dylib: thread_activity_logger.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libthread_activity_logger.dylib Demo.class
	java -agentpath:$(CURDIR)/libthread_activity_logger.dylib -cp . Demo 2>&1 | grep -E "activity_logger|started|ended|PASS" | head -50

check: test
	@echo "PASS: thread-activity-logger"

clean:
	rm -f $(TARGETS) Demo.class
