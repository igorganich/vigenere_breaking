# Everything the WebAssembly proof of concept serves (wasm/README.md), in one image:
#   make serve                       build it and serve it (LANGS="en" for English GPT-2 only)
#   docker build --build-arg LANGS="en de uk" -t vigenere-poc .
# The first build pulls Emscripten (about 1.5 GB) and downloads GPT-2 from Hugging Face
# (550-670 MB per language); later builds reuse both from Docker's cache.

# 1. The two WebAssembly modules.
FROM emscripten/emsdk:4.0.10 AS wasm
WORKDIR /src
COPY Makefile ./
COPY src src
COPY wasm wasm
RUN make wasm EMXX=em++

# 2. GPT-2 model files for the browser.  The download is a layer of its own, so a change to
#    the code repacks the models without downloading them again.
FROM debian:bookworm-slim AS models
RUN apt-get update && apt-get install -y --no-install-recommends g++ make curl ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
ARG LANGS="en de uk"
COPY tools/get_gpt2.sh tools/
RUN for l in $LANGS; do bash tools/get_gpt2.sh "$l"; done
COPY Makefile ./
COPY src src
COPY tools tools
RUN make gpt2-models LANGS="$LANGS" \
    && mkdir -p /out && for d in models/*/web; do mkdir -p "/out/$d" && cp "$d"/*.bin "/out/$d/"; done

# 3. The server: the pages, the language tables and the files built above.
FROM python:3.12-slim
RUN apt-get update && apt-get install -y --no-install-recommends openssl \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY txt txt
COPY wasm/serve.py wasm/
COPY wasm/web wasm/web
COPY --from=wasm /src/wasm/web/vigenere.js /src/wasm/web/vigenere.wasm /src/wasm/web/gpt2.js /src/wasm/web/gpt2.wasm wasm/web/
COPY --from=models /out/ ./
EXPOSE 8765 8443
CMD ["python3", "wasm/serve.py", "--bind", "0.0.0.0"]
