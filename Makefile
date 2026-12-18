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

$(PACK_BIN): tools/gpt2_compact.cpp src/gpt2.cpp src/dp.cpp src/gpt2.hpp src/dp.hpp src/tables.hpp | bin
	$(CXX) $(CXXFLAGS) -Isrc -o $@ tools/gpt2_compact.cpp src/gpt2.cpp src/dp.cpp

clean:
	rm -f $(BIN) $(TEST_BIN) $(TEST_LM) $(COST_BIN) $(PACK_BIN) $(WASM_OUT)

test: $(BIN) $(TEST_BIN) $(TEST_LM)
	$(TEST_BIN)
	$(TEST_LM)
	bash tests/run_tests.sh

# ---- WebAssembly proof of concept (wasm/README.md) ----------------------------------------
#   make serve          build everything in Docker (Dockerfile) and serve it: nothing else to install
#   make wasm           the two WebAssembly modules, with Emscripten in Docker
#   make gpt2-models    download GPT-2 (tools/get_gpt2.sh) and write the browser's model files
#   make serve-dev      serve this checkout without Docker (after make wasm and make gpt2-models)
#   make wasm-test      the WebAssembly search against the native one

# Emscripten from its Docker image; inside that image (the Dockerfile) EMXX=em++.
EMSDK_IMAGE = emscripten/emsdk:4.0.10
EMXX       ?= docker run --rm -u $(shell id -u):$(shell id -g) -v "$(CURDIR):/src" -w /src \
              -e EM_CACHE=/src/wasm/.emcache $(EMSDK_IMAGE) em++
EMFLAGS     = -std=c++17 -O3 -fwasm-exceptions -Isrc -lembind -sMODULARIZE=1 -sENVIRONMENT=worker,node \
              -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=32MB -sABORTING_MALLOC=0 -sFORCE_FILESYSTEM=1
WASM_JS     = wasm/web/vigenere.js
GPT2_JS     = wasm/web/gpt2.js
WASM_OUT    = $(WASM_JS) $(WASM_JS:.js=.wasm) $(GPT2_JS) $(GPT2_JS:.js=.wasm)

wasm: $(WASM_JS) $(GPT2_JS)

# The search: candidates and trigram ranking (worker.js, engine.js).
$(WASM_JS): wasm/api.cpp $(SRCS) $(HDRS)
	mkdir -p wasm/.emcache
	$(EMXX) $(EMFLAGS) wasm/api.cpp $(SRCS) \
	  -sEXPORT_NAME=VigenereModule -sMAXIMUM_MEMORY=2GB -sEXPORTED_RUNTIME_METHODS=FS -o $@

# GPT-2, loaded only for the re-ranking (gpt2_worker.js); WebAssembly SIMD.
$(GPT2_JS): wasm/gpt2_api.cpp src/gpt2.cpp src/dp.cpp src/gpt2.hpp src/dp.hpp src/tables.hpp
	mkdir -p wasm/.emcache
	$(EMXX) $(EMFLAGS) -msimd128 wasm/gpt2_api.cpp src/gpt2.cpp src/dp.cpp -lnodefs.js \
	  -sEXPORT_NAME=Gpt2Module -sMAXIMUM_MEMORY=4GB -sEXPORTED_FUNCTIONS=_malloc,_free \
	  -sEXPORTED_RUNTIME_METHODS=FS,NODEFS,HEAPU8 -o $@

# GPT-2 model files for the browser, per language, in models/<dir>/web/:
#   gpt2-full.bin   float32, the same scores as bin/vigenere                         (about 500 MB)
#   gpt2-16bit.bin  16-bit weights: within about 0.01 nats, only near-ties swap      (about 250 MB)
#   gpt2-light.bin  8-bit layers, 16-bit token embeddings: within about 1 nat        (about 170 MB)
# Each language downloads 550-670 MB from Hugging Face.  make gpt2-models LANGS=en for one.
LANGS       ?= en de uk
GPT2_en      = gpt2
GPT2_de      = gpt2-de
GPT2_uk      = gpt2-uk
LANG_gpt2    = en
LANG_gpt2-de = de
LANG_gpt2-uk = uk
GPT2_MODELS  = $(foreach l,$(LANGS),models/$(GPT2_$(l))/web/gpt2-light.bin)

gpt2-models: $(GPT2_MODELS)

models/%/model.safetensors:
	bash tools/get_gpt2.sh $(LANG_$*)

models/%/web/gpt2-light.bin: models/%/model.safetensors $(PACK_BIN)
	mkdir -p $(@D)
	$(PACK_BIN) pack models/$* $(@D)/gpt2-full.bin 32
	$(PACK_BIN) pack models/$* $(@D)/gpt2-16bit.bin 16
	$(PACK_BIN) pack models/$* $@ 8 0 16

# make serve: one image with everything (Dockerfile), then served on
#   http://localhost:8765/wasm/web/          this computer
#   https://<LAN_IP>:8443/wasm/web/          phones and computers on the network (self-signed)
# The certificate is kept in a Docker volume, so browsers warn only once.
IMAGE  ?= vigenere-poc
LAN_IP ?= $(shell (ip -4 route get 192.0.2.1 2>/dev/null | awk '{for (i = 1; i < NF; i++) if ($$i == "src") print $$(i + 1)}'; \
                   ipconfig getifaddr en0 2>/dev/null) | head -1)

image:
	docker build --build-arg LANGS="$(LANGS)" -t $(IMAGE) .

serve: image
	docker run --rm --init -p 127.0.0.1:8765:8765 -p 8443:8443 -v vigenere-poc-cert:/app/wasm/.cert \
	  $(IMAGE) python3 wasm/serve.py --bind 0.0.0.0 $(if $(LAN_IP),--lan $(LAN_IP))

serve-dev:
	python3 wasm/serve.py --lan auto

wasm-test: $(BIN) $(WASM_JS)
	bash wasm/test.sh

.PHONY: all clean test wasm gpt2-models image serve serve-dev wasm-test
