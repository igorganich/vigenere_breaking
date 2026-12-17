CXX      = g++
CXXFLAGS = -std=c++17 -O3 -march=native -funroll-loops -flto=auto \
           -Wall -Wextra -Wpedantic -pthread
SRCS     = src/dp.cpp src/index.cpp src/gpt2.cpp src/rescore.cpp
HDRS     = src/tables.hpp src/model.hpp src/cipher.hpp src/dp.hpp src/index.hpp src/gpt2.hpp src/rescore.hpp
BIN      = bin/vigenere
TEST_BIN = bin/test_dp
TEST_LM  = bin/test_gpt2
COST_BIN = bin/search_cost
PACK_BIN = bin/gpt2_compact

all: bin $(BIN)

bin:
	mkdir -p bin

$(BIN): src/main.cpp $(SRCS) $(HDRS)
	$(CXX) $(CXXFLAGS) -o $@ src/main.cpp $(SRCS)

$(TEST_BIN): tests/test_dp.cpp $(SRCS) $(HDRS)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ tests/test_dp.cpp $(SRCS)

$(TEST_LM): tests/test_gpt2.cpp src/gpt2.cpp src/dp.cpp src/gpt2.hpp src/dp.hpp src/tables.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ tests/test_gpt2.cpp src/gpt2.cpp src/dp.cpp

$(COST_BIN): bench/search_cost.cpp src/dp.cpp src/dp.hpp src/tables.hpp src/cipher.hpp src/lang.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ bench/search_cost.cpp src/dp.cpp

$(PACK_BIN): tools/gpt2_compact.cpp src/gpt2.cpp src/dp.cpp src/gpt2.hpp src/dp.hpp src/tables.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ tools/gpt2_compact.cpp src/gpt2.cpp src/dp.cpp

clean:
	rm -f $(BIN) $(TEST_BIN) $(TEST_LM) $(COST_BIN) $(PACK_BIN)

test: $(BIN) $(TEST_BIN) $(TEST_LM)
	$(TEST_BIN)
	$(TEST_LM)
	bash tests/run_tests.sh

.PHONY: all clean test
