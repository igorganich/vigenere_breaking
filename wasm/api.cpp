// WebAssembly interface for a browser worker (Emscripten, embind).  Everything is exchanged
// as JSON strings.  The work is split into units (CrackSession) that JavaScript runs one call
// at a time, so the worker gets back to its event loop between units: progress can be
// shown, a run cancelled, and units spread over several workers whose lists are merged.
//
//   load(lang)                        read /data/<lang>/ (written by the worker) -> {ok, words}
//   start(text, maxKeyLength, depth, top, buffer, maxBytes)
//                                     -> {cipher, n, alphabet, units: [[kl, depth, part, parts]], notes}
//   run(kl, depth, part, parts, limit)  -> {found, kept, over, tooBig, ms, peakStates, columnsMB}
//                                     tooBig: the part outgrew maxBytes and kept nothing; search
//                                     its A parts with one more prefix letter instead
//   drop(kl)                          forget a key length's list (over the limit)
//   best(kl)                          -> [[score, "record"], ...], best first
//   describe(["record", ...])         -> [{key, plain, words, sentence, keyLength, score}]
//                                        (sentence: as GPT-2 reads it, see rescore.hpp)
//   heapMB()                          size of the WebAssembly memory
//
// Errors (out of memory included) come back as {"error": "..."}.

#include <emscripten/bind.h>
#include <emscripten/heap.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <new>
#include <string>
#include <vector>
#include "cipher.hpp"
#include "index.hpp"
#include "lang.hpp"
#include "model.hpp"
#include "rescore.hpp"
#include "tables.hpp"

namespace {

std::unique_ptr<Dictionary>    g_dict;
std::unique_ptr<LanguageModel> g_model;
std::unique_ptr<CrackSession>  g_session;

std::string esc(const std::string& s)
{
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o;
}

std::string num(double v)
{
    if (!std::isfinite(v)) return "null";
    char b[32];
    std::snprintf(b, sizeof b, "%.17g", v);
    return b;
}

std::string error(const std::string& what) { return "{\"error\":\"" + esc(what) + "\"}"; }

template <class F>
std::string guarded(F&& f)
{
    try { return f(); }
    catch (const std::bad_alloc&) { return error("out of memory"); }
    catch (const std::exception& e) { return error(e.what()); }
}

std::string load(std::string lang)
{
    return guarded([&]{
        const Language* l = find_language(lang);
        if (!l) throw std::runtime_error("unknown language " + lang);
        g_session.reset();
        g_model.reset();
        g_dict.reset();
        const std::string dir = "/data/" + l->code;
        g_dict = std::make_unique<Dictionary>(load_dictionary(dir + "/words.txt", {}, l->singles, l->alphabet));
        g_dict->lang = l->code;
        load_display(*g_dict, dir + "/display.txt");
        g_model = std::make_unique<LanguageModel>(load_model(ModelKind::Trigram, *g_dict, dir));
        return "{\"ok\":true,\"words\":" + std::to_string(g_dict->words.size()) + "}";
    });
}

std::string start(std::string text, int max_key_length, int depth, int top, double buffer, double max_bytes)
{
    return guarded([&]{
        if (!g_dict) throw std::runtime_error("no language loaded");
        const std::string cipher = g_dict->alphabet.letters_of(text);
        if (cipher.size() < 2 || cipher.size() > 25)
            throw std::runtime_error("the ciphertext must have 2 to 25 letters (it has " + std::to_string(cipher.size()) + ")");
        g_session.reset();
        g_session = std::make_unique<CrackSession>(cipher, *g_dict, *g_model, (size_t)top, (size_t)buffer, 1,
                                                   (size_t)max_bytes);
        std::vector<std::string> notes;
        const auto units = g_session->plan(max_key_length, depth, &notes);
        std::string o = "{\"cipher\":\"" + esc(g_dict->alphabet.decode(cipher)) + "\",\"n\":" + std::to_string(cipher.size()) +
                        ",\"alphabet\":" + std::to_string(g_dict->alphabet.size()) + ",\"units\":[";
        for (size_t i = 0; i < units.size(); i++)
            o += (i ? "," : "") + std::string("[") + std::to_string(units[i].key_length) + "," + std::to_string(units[i].depth) +
                 "," + std::to_string(units[i].part) + "," + std::to_string(units[i].parts) + "]";
        o += "],\"notes\":[";
        for (size_t i = 0; i < notes.size(); i++) o += (i ? ",\"" : "\"") + esc(notes[i]) + "\"";
        return o + "]}";
    });
}

std::string run(int kl, int depth, double part, double parts, double limit)
{
    return guarded([&]{
        if (!g_session) throw std::runtime_error("no ciphertext");
        const auto t0 = std::chrono::steady_clock::now();
        const auto r = g_session->run(CrackUnit{kl, depth, (size_t)part, (size_t)parts}, (size_t)limit);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return "{\"found\":" + std::to_string(r.found) + ",\"kept\":" + std::to_string(r.kept) +
               ",\"over\":" + (r.over ? "true" : "false") + ",\"tooBig\":" + (r.too_big ? "true" : "false") +
               ",\"ms\":" + num(ms) +
               ",\"peakStates\":" + std::to_string(r.stats.peak_states) +
               ",\"columnsMB\":" + num(r.stats.layer_bytes / 1e6) + "}";
    });
}

std::string drop(int kl)
{
    return guarded([&]{
        if (g_session) g_session->drop(kl);
        return std::string("{\"ok\":true}");
    });
}

std::string best(int kl)
{
    return guarded([&]{
        if (!g_session) throw std::runtime_error("no ciphertext");
        std::string o = "[";
        bool first = true;
        for (const auto& e : g_session->best(kl)) {
            o += (first ? "[" : ",[") + num(e.score) + ",\"" + std::to_string(e.record) + "\"]";
            first = false;
        }
        return o + "]";
    });
}

std::string describe(std::string records_json)
{
    return guarded([&]{
        if (!g_session) throw std::runtime_error("no ciphertext");
        std::vector<uint64_t> records;
        for (size_t i = 0; i < records_json.size(); i++)
            if (records_json[i] == '"') {
                const size_t e = records_json.find('"', i + 1);
                records.push_back(std::stoull(records_json.substr(i + 1, e - i - 1)));
                i = e;
            }
        std::string o = "[";
        const auto& a = g_dict->alphabet;
        bool first = true;
        for (const auto& c : g_session->describe(records)) {
            std::string words;                     // "[word:rank][..]" -> "word word"
            for (size_t i = 0; i < c.words.size(); i++) {
                if (c.words[i] == '[') { if (!words.empty()) words += ' '; continue; }
                if (c.words[i] == ':') { i = c.words.find(']', i); continue; }
                words += c.words[i];
            }
            o += (first ? "{" : ",{") + std::string("\"key\":\"") + esc(a.decode(c.key)) + "\",\"plain\":\"" + esc(a.decode(c.plain)) +
                 "\",\"words\":\"" + esc(a.decode(words)) + "\",\"sentence\":\"" + esc(lm_sentence(c.plain, c.words, g_dict.get())) +
                 "\",\"keyLength\":" + std::to_string(c.key.size()) + ",\"score\":" + num(c.score) + "}";
            first = false;
        }
        return o + "]";
    });
}

double heap_mb() { return emscripten_get_heap_size() / 1e6; }

} // namespace

EMSCRIPTEN_BINDINGS(vigenere) {
    emscripten::function("load", &load);
    emscripten::function("start", &start);
    emscripten::function("run", &run);
    emscripten::function("drop", &drop);
    emscripten::function("best", &best);
    emscripten::function("describe", &describe);
    emscripten::function("heapMB", &heap_mb);
}
