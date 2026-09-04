CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -Wall

all: hotpatch_test

hotpatch_test: hotpatch_test.cpp hotpatch.h
	$(CXX) $(CXXFLAGS) -o $@ hotpatch_test.cpp
	@echo "Built: $@"

test: hotpatch_test
	./hotpatch_test

clean:
	rm -f hotpatch_test
