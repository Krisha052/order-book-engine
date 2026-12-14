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
PROBE_SRC  := src/probe/schedule.cpp src/probe/log.cpp
PROBE_HDRS := $(wildcard include/probe/*.hpp) $(wildcard include/exchange/*.hpp)

PY      ?= python3
VENV    := .venv
VPY     := $(VENV)/bin/python
EXP     ?= baseline
SEED    ?= 1

.PHONY: all test integration integration-batch integration-probe tsan bench clean probe pyenv pytest experiment baseline-runs batching-sweep batching-controls blind-batching blind-estimate blind-score report

all: bin/obbench bin/obgen bin/obreplay bin/obexchange bin/obprobe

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

# ---------------------------------------------------------------- probe

probe: bin/obprobe

bin/obprobe: apps/probe.cpp $(PROBE_SRC) src/exchange/protocol.cpp $(PROBE_HDRS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(RELEASE) $(INCLUDES) apps/probe.cpp $(PROBE_SRC) src/exchange/protocol.cpp $(THREADS) -o $@

bin/obprobe-asan: apps/probe.cpp $(PROBE_SRC) src/exchange/protocol.cpp $(PROBE_HDRS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(SANITIZE) $(INCLUDES) apps/probe.cpp $(PROBE_SRC) src/exchange/protocol.cpp $(THREADS) -o $@

bin/obptests: tests/test_probe.cpp tests/harness.hpp $(PROBE_SRC) src/exchange/protocol.cpp $(PROBE_HDRS) | bin
	$(CXX) $(CXXSTD) $(WARN) $(SANITIZE) $(INCLUDES) tests/test_probe.cpp $(PROBE_SRC) src/exchange/protocol.cpp $(THREADS) -o $@

# ---------------------------------------------------------------- test targets

test: bin/obtests bin/obxtests bin/obptests
	./bin/obtests
	./bin/obxtests
	./bin/obptests

# Exchange (ASan + UBSan build) + scripted and lockstep client over loopback.
integration: bin/obexchange-asan bin/obitest
	./tests/integration.sh ./bin/obexchange-asan

# The same lockstep integration test against an exchange batching every 500 us.
integration-batch: bin/obexchange-asan bin/obitest
	EXCHANGE_ARGS="--config configs/batch_500.conf" ./tests/integration.sh ./bin/obexchange-asan

# ThreadSanitizer: ring stress test, then the integration run against a TSan exchange.
tsan: bin/obxtests-tsan bin/obexchange-tsan bin/obitest
	./bin/obxtests-tsan ring_
	./tests/integration.sh ./bin/obexchange-tsan
	EXCHANGE_ARGS="--config configs/batch_500.conf" ./tests/integration.sh ./bin/obexchange-tsan

# Short E0 run (ASan exchange and probe) reconciled against the truth log.
integration-probe: bin/obexchange-asan bin/obprobe-asan
	$(PY) -m analysis.run_experiment --exp baseline --seeds 1 --out build/probe_itest \
	  --exchange bin/obexchange-asan --probe bin/obprobe-asan -- --trials 1000 --warmup 50 --mean-gap-us 500
	$(PY) -m analysis.run_experiment --exp pairs --seeds 1 --out build/probe_itest --config configs/batch_500.conf \
	  --exchange bin/obexchange-asan --probe bin/obprobe-asan -- --pairs-per-delta 10 --warmup-pairs 5 --pair-gap-us 1000

# ---------------------------------------------------------------- experiments and analysis

pyenv: $(VENV)/.installed
$(VENV)/.installed: analysis/requirements.txt
	$(PY) -m venv $(VENV)
	$(VPY) -m pip install --quiet --upgrade pip
	$(VPY) -m pip install --quiet -r analysis/requirements.txt
	touch $@

pytest: pyenv
	$(VPY) -m unittest discover -s analysis/tests -t . -v

experiment: bin/obexchange bin/obprobe
	$(PY) -m analysis.run_experiment --exp $(EXP) --seeds $(SEED)

baseline-runs: bin/obexchange bin/obprobe
	$(PY) -m analysis.run_experiment --exp baseline --seeds 1,2,3,4,5

# Milestone 4 confirmatory sweep: 8 intervals x 3 replicates + 6 controls, seeds 401-406 (~35 min).
batching-sweep: bin/obexchange bin/obprobe
	$(PY) -m analysis.batching_sweep --first-seed 401

# 24 more batching-off controls (seeds 501-524), same frozen rules, for the false-detection rate (~30 min).
batching-controls: bin/obexchange bin/obprobe
	$(PY) -m analysis.batching_sweep --name batching_controls --reps 0 --controls 24 --first-seed 501

# Blind test of micro-batching (DESIGN.md section 9): draw + seal + 40 runs (~50 min, AC power, clean tree),
# then estimate from visible files only, commit estimates.json, then unseal and score.
blind-batching: bin/obexchange bin/obprobe
	$(PY) -m analysis.blind_batching run
blind-estimate: pyenv
	$(VPY) -m analysis.blind_batching estimate $(if $(BLINDSET),--set $(BLINDSET))
blind-score: pyenv
	$(VPY) -m analysis.blind_batching score $(if $(BLINDSET),--set $(BLINDSET))

# Uses the newest run set of $(EXP) unless RUNSET=runs/<set> is given.
report: pyenv
	$(VPY) -m analysis.report_$(EXP) $(or $(RUNSET),$$(cat runs/latest_$(EXP))) $(if $(INVSET),--investigation $(INVSET)) $(if $(CTRLSET),--extra-controls $(CTRLSET)) $(if $(MORECTRL),--more-controls $(MORECTRL))

bench: bin/obbench
	./bin/obbench --events 5000000 --runs 5

bin build:
	mkdir -p $@

clean:
	rm -rf bin build
