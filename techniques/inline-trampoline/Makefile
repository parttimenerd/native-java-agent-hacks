CXX      ?= c++
# -fcf-protection=none: disable CET/IBT on x86_64 — this demo patches text
# and uses hand-written bounce stubs that do not carry endbr64 prefixes,
# so IBT would fault on the first indirect call into the stub.
CXXFLAGS  = -std=c++17 -O1 -Wall
CXXFLAGS += $(shell $(CXX) -fcf-protection=none -x c++ /dev/null -c -o /dev/null 2>/dev/null && echo "-fcf-protection=none")

all: demo

demo: demo.cpp
	$(CXX) $(CXXFLAGS) -o demo demo.cpp
	@echo "Built: demo"

run: demo
	./demo

test:
	$(CXX) $(CXXFLAGS) -o demo demo.cpp
	@./demo | grep -q 'PASS: inline-trampoline' \
	  && echo "PASS: inline-trampoline" \
	  || { ./demo; echo "FAIL: inline-trampoline"; exit 1; }

check: test

clean:
	rm -f demo
