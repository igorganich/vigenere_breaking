// GPT-2 small (src/gpt2.cpp) for the browser: a separate WebAssembly module, loaded only when
// the user asks for the GPT-2 re-ranking.  Results are JSON strings; errors {"error": ...}.
//
//   load(dir)            -> {"ms": ...}                 a Hugging Face model in the module's file system
//   loadCompact(ptr, n)  -> {"ms": ...}                 a compact file (bin/gpt2_compact) the caller
//                                                       wrote to malloc'd memory, which the model keeps
//   logprob(textsJson)   -> {"lp": [...], "ms": ...}    total log P of each text, in nats
//   heapMB()             -> WebAssembly memory in MB
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <emscripten/bind.h>
#include <emscripten/heap.h>
#include <memory>
#include <string>
#include <vector>
#include "gpt2.hpp"

namespace {

std::unique_ptr<Gpt2> lm;

double now_ms()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string quote(const std::string& s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if ((unsigned char)c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += c;
    }
    return out + "\"";
}

std::string error(const std::exception& e) { return "{\"error\":" + quote(e.what()) + "}"; }

// A JSON array of strings, as JSON.stringify writes it.
std::vector<std::string> parse_strings(const std::string& s)
{
    std::vector<std::string> out;
    size_t i = 0;
    auto fail = [] { throw std::runtime_error("logprob: expected a JSON array of strings"); };
    auto ws = [&] { while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\t' || s[i] == '\r')) i++; };
    ws(); if (i >= s.size() || s[i++] != '[') fail();
    ws(); if (i < s.size() && s[i] == ']') return out;
    while (true) {
        ws(); if (i >= s.size() || s[i++] != '"') fail();
        std::string v;
        while (true) {
            if (i >= s.size()) fail();
            char c = s[i++];
            if (c == '"') break;
            if (c != '\\') { v += c; continue; }
            if (i >= s.size()) fail();
            char e = s[i++];
            if (e == 'u') {
                if (i + 4 > s.size()) fail();
                unsigned cp = std::stoul(s.substr(i, 4), nullptr, 16);
                i += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                    unsigned lo = std::stoul(s.substr(i + 2, 4), nullptr, 16);
                    i += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                if (cp < 0x80) v += (char)cp;
                else if (cp < 0x800) { v += (char)(0xC0 | cp >> 6); v += (char)(0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { v += (char)(0xE0 | cp >> 12); v += (char)(0x80 | (cp >> 6 & 0x3F)); v += (char)(0x80 | (cp & 0x3F)); }
                else { v += (char)(0xF0 | cp >> 18); v += (char)(0x80 | (cp >> 12 & 0x3F)); v += (char)(0x80 | (cp >> 6 & 0x3F)); v += (char)(0x80 | (cp & 0x3F)); }
            } else {
                v += e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == 'b' ? '\b' : e == 'f' ? '\f' : e;
            }
        }
        out.push_back(std::move(v));
        ws(); if (i >= s.size()) fail();
        if (s[i] == ',') { i++; continue; }
        if (s[i] == ']') return out;
        fail();
    }
}

std::string load(const std::string& dir)
{
    try {
        const double t0 = now_ms();
        lm.reset();
        lm = std::make_unique<Gpt2>(dir);
        char b[64]; std::snprintf(b, sizeof b, "{\"ms\":%.1f}", now_ms() - t0);
        return b;
    } catch (const std::exception& e) { return error(e); }
}

std::string load_compact(uintptr_t ptr, size_t size)
{
    std::shared_ptr<const uint8_t> blob((const uint8_t*)ptr, [](const uint8_t* p){ std::free((void*)p); });
    try {
        const double t0 = now_ms();
        lm.reset();
        lm = std::make_unique<Gpt2>(blob, size);
        char b[64]; std::snprintf(b, sizeof b, "{\"ms\":%.1f}", now_ms() - t0);
        return b;
    } catch (const std::exception& e) { return error(e); }
}

std::string logprob(const std::string& texts_json)
{
    try {
        if (!lm) throw std::runtime_error("no GPT-2 model loaded");
        const double t0 = now_ms();
        const auto lp = lm->logprob(parse_strings(texts_json), 1);
        std::string out = "{\"lp\":[";
        for (size_t i = 0; i < lp.size(); i++) {
            char b[32]; std::snprintf(b, sizeof b, "%s%.6f", i ? "," : "", lp[i]);
            out += b;
        }
        char b[48]; std::snprintf(b, sizeof b, "],\"ms\":%.1f}", now_ms() - t0);
        return out + b;
    } catch (const std::exception& e) { return error(e); }
}

double heap_mb() { return emscripten_get_heap_size() / 1e6; }

} // namespace

EMSCRIPTEN_BINDINGS(gpt2) {
    emscripten::function("load", &load);
    emscripten::function("loadCompact", &load_compact);
    emscripten::function("logprob", &logprob);
    emscripten::function("heapMB", &heap_mb);
}
