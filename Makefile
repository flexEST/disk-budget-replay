CXX ?= c++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -Wpedantic

.PHONY: all test clean
all: disk-replay

disk-replay: replay.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

test: disk-replay
	python3 -m unittest discover -s tests -v

clean:
	rm -f disk-replay
