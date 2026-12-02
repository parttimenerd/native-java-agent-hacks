CXX      ?= c++
CXXFLAGS  = -std=c++17 -O1 -Wall

all: demo

demo: demo.cpp
	$(CXX) $(CXXFLAGS) -o demo demo.cpp
	@echo "Built: demo"

run: demo
	./demo

check: demo
	@./demo | grep -q 'PASS: method-ptr-surgery' \
	  && echo "PASS: method-ptr-surgery" \
	  || { ./demo; echo "FAIL: method-ptr-surgery"; exit 1; }

clean:
	rm -f demo
