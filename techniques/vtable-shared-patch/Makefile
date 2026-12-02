CXX      ?= c++
CXXFLAGS  = -std=c++17 -O1 -Wall

all: demo

demo: demo.cpp
	$(CXX) $(CXXFLAGS) -o demo demo.cpp
	@echo "Built: demo"

run: demo
	./demo

test:
	$(CXX) $(CXXFLAGS) -o demo demo.cpp
	@./demo | grep -q 'PASS: vtable-shared-patch' \
	  && echo "PASS: vtable-shared-patch" \
	  || { ./demo; echo "FAIL: vtable-shared-patch"; exit 1; }

check: test

clean:
	rm -f demo
