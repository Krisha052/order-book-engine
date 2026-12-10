CXX      ?= c++
CXXSTD   := -std=c++20
WARN     := -Wall -Wextra -Wpedantic -Wshadow
INCLUDES := -Iinclude
RELEASE  := -O3 -DNDEBUG -flto
SANITIZE := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
TSAN     := -O1 -g -fsanitize=thread -fno-omit-frame-pointer
THREADS  := -pthread

LIB_SRC  := src/order_book.cpp src/order_flow.cpp
HEADERS  := $(wildcard include/orderbook/*.hpp)

EX_SRC     := src/exchange/protocol.cpp src/exchange/core.cpp src/exchange/config.cpp
RT_SRC     := src/exchange/runtime.cpp
EX_HEADERS := $(wildcard include/exchange/*.hpp) $(HEADERS)

.PHONY: all test integration tsan bench clean

all: bin/obbench bin/obgen bin/obreplay bin/obexchange

# ---------------------------------------------------------------- order book (unchanged)

bin/obbench: apps/bench.cpp $(LIB_SRC) $(HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(RELEASE) $(INCLUDES) apps/bench.cpp $(LIB_SRC) -o $@

bin/obgen: apps/gen.cpp $(LIB_SRC) $(HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(RELEASE) $(INCLUDES) apps/gen.cpp $(LIB_SRC) -o $@

bin/obreplay: apps/replay.cpp $(LIB_SRC) $(HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(RELEASE) $(INCLUDES) apps/replay.cpp $(LIB_SRC) -o $@

bin/obtests: tests/test_main.cpp tests/reference_book.hpp $(LIB_SRC) $(HEADERS) | bin build
	$(CXX) $(CXXSTD) $(WARN) $(SANITIZE) $(INCLUDES) tests/test_main.cpp $(LIB_SRC) -o $@

# ---------------------------------------------------------------- exchange

bin/obexchange: apps/exchange.cpp $(EX_SRC) $(RT_SRC) $(LIB_SRC) $(EX_HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(RELEASE) $(INCLUDES) apps/exchange.cpp $(EX_SRC) $(RT_SRC) $(LIB_SRC) $(THREADS) -o $@

bin/obexchange-asan: apps/exchange.cpp $(EX_SRC) $(RT_SRC) $(LIB_SRC) $(EX_HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(SANITIZE) $(INCLUDES) apps/exchange.cpp $(EX_SRC) $(RT_SRC) $(LIB_SRC) $(THREADS) -o $@

bin/obexchange-tsan: apps/exchange.cpp $(EX_SRC) $(RT_SRC) $(LIB_SRC) $(EX_HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(TSAN) $(INCLUDES) apps/exchange.cpp $(EX_SRC) $(RT_SRC) $(LIB_SRC) $(THREADS) -o $@

bin/obxtests: tests/test_exchange.cpp tests/harness.hpp $(EX_SRC) $(LIB_SRC) $(EX_HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(SANITIZE) $(INCLUDES) tests/test_exchange.cpp $(EX_SRC) $(LIB_SRC) $(THREADS) -o $@

bin/obxtests-tsan: tests/test_exchange.cpp tests/harness.hpp $(EX_SRC) $(LIB_SRC) $(EX_HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(TSAN) $(INCLUDES) tests/test_exchange.cpp $(EX_SRC) $(LIB_SRC) $(THREADS) -o $@

bin/obitest: tests/integration_client.cpp $(EX_SRC) $(LIB_SRC) $(EX_HEADERS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(SANITIZE) $(INCLUDES) tests/integration_client.cpp $(EX_SRC) $(LIB_SRC) $(THREADS) -o $@

# ---------------------------------------------------------------- test targets

test: bin/obtests bin/obxtests
	./bin/obtests
	./bin/obxtests

# Exchange (ASan + UBSan build) + scripted and lockstep client over loopback.
integration: bin/obexchange-asan bin/obitest
	./tests/integration.sh ./bin/obexchange-asan

# ThreadSanitizer: ring stress test, then the integration run against a TSan exchange.
tsan: bin/obxtests-tsan bin/obexchange-tsan bin/obitest
	./bin/obxtests-tsan ring_
	./tests/integration.sh ./bin/obexchange-tsan

bench: bin/obbench
	./bin/obbench --events 5000000 --runs 5

bin build:
	mkdir -p $@

clean:
	rm -rf bin build
