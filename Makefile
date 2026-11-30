CXX      ?= c++
CXXSTD   := -std=c++20
WARN     := -Wall -Wextra -Wpedantic -Wshadow
INCLUDES := -Iinclude
RELEASE  := -O3 -DNDEBUG -flto
SANITIZE := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

LIB_SRC  := src/order_book.cpp src/order_flow.cpp
HEADERS  := $(wildcard include/orderbook/*.hpp)

.PHONY: all test bench clean

all: bin/obbench bin/obgen bin/obreplay

bin/obbench: apps/bench.cpp $(LIB_SRC) $(HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(RELEASE) $(INCLUDES) apps/bench.cpp $(LIB_SRC) -o $@

bin/obgen: apps/gen.cpp $(LIB_SRC) $(HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(RELEASE) $(INCLUDES) apps/gen.cpp $(LIB_SRC) -o $@

bin/obreplay: apps/replay.cpp $(LIB_SRC) $(HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(RELEASE) $(INCLUDES) apps/replay.cpp $(LIB_SRC) -o $@

bin/obtests: tests/test_main.cpp tests/reference_book.hpp $(LIB_SRC) $(HEADERS) | bin build
	$(CXX) $(CXXSTD) $(WARN) $(SANITIZE) $(INCLUDES) tests/test_main.cpp $(LIB_SRC) -o $@

test: bin/obtests
	./bin/obtests

bench: bin/obbench
	./bin/obbench --events 5000000 --runs 5

bin build:
	mkdir -p $@

clean:
	rm -rf bin build
