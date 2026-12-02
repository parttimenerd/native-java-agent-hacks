CXX      ?= c++
CXXFLAGS  = -std=c++17 -O1 -Wall

all: demo

demo: demo.cpp
	$(CXX) $(CXXFLAGS) -o demo demo.cpp
	@echo "Built: demo"

run: demo
	./demo

check: demo
	@./demo | grep -q 'PASS: vtable-instance-patch' \
	  && echo "PASS: vtable-instance-patch" \
	  || { ./demo; echo "FAIL: vtable-instance-patch"; exit 1; }

clean:
	rm -f demo
