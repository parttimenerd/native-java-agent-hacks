CXX      ?= c++
CXXFLAGS  = -std=c++17 -O1 -Wall

# dl_iterate_phdr lives in -ldl on Linux; nothing extra needed on macOS.
UNAME := $(shell uname -s)
ifeq ($(UNAME),Linux)
  LDFLAGS = -ldl
else
  LDFLAGS =
endif

all: demo

demo: demo.cpp
	$(CXX) $(CXXFLAGS) -o demo demo.cpp $(LDFLAGS)
	@echo "Built: demo"

run: demo
	./demo

test:
	$(CXX) $(CXXFLAGS) -o demo demo.cpp $(LDFLAGS)
	@./demo | grep -q 'PASS: find-symbol' \
	  && echo "PASS: find-symbol" \
	  || { ./demo; echo "FAIL: find-symbol"; exit 1; }

check: test

clean:
	rm -f demo
