include ../common.mk

TARGETS = libthread_activity_logger.dylib
all: $(TARGETS) Demo.class

libthread_activity_logger.dylib: thread_activity_logger.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libthread_activity_logger.dylib Demo.class
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/libthread_activity_logger.dylib -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -50; \
	printf '%s\n' "$$output" | grep -q 'loaded and tracking thread lifecycle'; \
	printf '%s\n' "$$output" | grep -q "thread_activity_logger: thread started '"; \
	printf '%s\n' "$$output" | grep -q 'PASS: thread-activity-logger demo completed'

check: test
	@echo "PASS: thread-activity-logger"

clean:
	rm -f $(TARGETS) Demo.class
