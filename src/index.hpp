#pragma once
#include "dp.hpp"
#include "model.hpp"
#include "tables.hpp"
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// ── Candidate index file ──────────────────────────────────────────────────────
//
// A text header padded to INDEX_HEADER_BYTES, then one 8-byte record per candidate, sorted
// by score (rank 1 = most probable).  A record holds the key length in its top 6 bits and
// the key packed base 26 below; plaintext, word split and score are recomputed from the
// key when read, so rank r is at byte INDEX_HEADER_BYTES + 8·(r − 1).
//
// Header lines:  VIGIDX 1 / cipher <text> / lang <code> / dict <fingerprint> <words> /
//                model <name> <fingerprint> / max_key_length <n> / count <n> /
//                kl <len> <count> ... / note <text> ... / end
// An index without a model line was ranked by the removed zipf model; `rerank` updates it.

static constexpr size_t INDEX_HEADER_BYTES = 4096;

struct IndexOptions {
    int    threads        = 0;              // 0 = all hardware threads
    int    max_key_length = 12;
    // Candidates the index may hold in total.  Candidates are kept on disk while building
    // (about 24 bytes each at the peak, 8 in the finished index), so this bounds disk space
    // and time, not memory: the default allows about 24 GB of temporary files and an 8 GB
    // index.  A key length that would exceed it is skipped with a note: with that many
    // readings it carries almost no information.
    size_t max_candidates = 1'000'000'000;
    // Records sorted in memory at a time while ranking (16 bytes each, so about 1 GB);
    // more are sorted on disk.
    size_t sort_chunk = 64u << 20;
};

struct IndexSummary {
    size_t count = 0;
    std::vector<std::pair<int, size_t>> per_key_length;   // (key length, candidates)
    std::vector<std::string> notes;                       // e.g. key lengths skipped
};

// Full-vocabulary search over key lengths 1..min(max_key_length, len − 1); writes the index,
// ranked by `model`.  Progress lines go to stderr.  Throws std::runtime_error on failure.
IndexSummary build_index(const std::string& cipher, const Dictionary& dict, const LanguageModel& model,
                         const IndexOptions& opt, const std::string& path);

struct Candidate {
    size_t      rank;
    std::string key, plain, words;
    double      score;
};

// ── The best candidates without an index file ─────────────────────────────────
//
// For machines without much memory or a disk (a browser): the same search and ranking as
// build_index, but only the best `top` candidates are kept, in a heap, so memory does not
// grow with the number of candidates.  The list equals the first `top` ranks of the index
// build_index would write.  Each key length can be searched in parts split by key prefix
// (SearchOptions::prefix), which bounds the memory of the search itself.

struct CrackProgress {
    int    key_length;         // being searched
    size_t part, parts;        // parts of this key length done, and in all
    size_t candidates;         // found so far, all key lengths
};

struct CrackOptions {
    int    threads        = 1;
    int    max_key_length = 12;
    size_t max_candidates = 1'000'000'000;   // as in IndexOptions: per run, all key lengths
    size_t top            = 10000;           // candidates kept
    int    split_depth    = 0;               // key lengths 5+ are searched in A^depth parts
    size_t buffer         = 8'000'000;       // SearchOptions::buffer
    size_t max_bytes      = 0;               // SearchOptions::max_bytes: a part whose columns
                                             // outgrow it is searched in 26 smaller parts
    // Called after every part; returning false stops the run (CrackResult::stopped).
    std::function<bool(const CrackProgress&)> progress;
};

struct CrackResult {
    std::vector<Candidate> best;   // rank 1 first
    IndexSummary summary;          // candidates per key length, key lengths skipped
    bool stopped = false;          // progress returned false; `best` covers what was searched
};

CrackResult crack_top(const std::string& cipher, const Dictionary& dict, const LanguageModel& model,
                      const CrackOptions& opt);

// The search of crack_top in units that can be run one at a time, in any order, or spread
// over several sessions (browser workers) whose lists are then merged.  A unit is one key
// length, or one key prefix of it; each session keeps the best `top` of every key length.
struct CrackUnit {
    int    key_length;
    int    depth;              // letters of the key prefix (0: the whole key length)
    size_t part, parts;        // the prefix, as a number base A, of A^depth
};

struct ScoredRecord {
    double   score;
    uint64_t record;           // the key, as stored in an index
};
// Better first: higher score, ties by record (the index order).
bool better(const ScoredRecord& a, const ScoredRecord& b);

class CrackSession {
public:
    CrackSession(const std::string& cipher, const Dictionary& dict, const LanguageModel& model,
                 size_t top, size_t buffer = 8'000'000, int threads = 1, size_t max_bytes = 0);

    // The units of key lengths 1..min(max_key_length, len - 1), shortest key first; key
    // lengths 5+ are split into A^split_depth parts.  Key lengths whose ciphertext repeats
    // with their period carry no information and get no units, but a note.
    std::vector<CrackUnit> plan(int max_key_length, int split_depth, std::vector<std::string>* notes) const;

    struct UnitResult {
        size_t found = 0;      // keys the search found (stops just over `limit`)
        size_t kept  = 0;      // of them, not a repeat of a shorter key: the candidates
        bool   over  = false;  // more than `limit` keys; drop() the key length
        bool   too_big = false;   // over max_bytes, nothing kept: search refine(unit) instead
        SearchStats stats;
    };
    // Search one unit and keep the best of its candidates.
    UnitResult run(const CrackUnit& unit, size_t limit);
    // The A units of a unit's key prefixes one letter longer (they cover the same keys).
    // Throws std::runtime_error if the prefix is already the whole key.
    std::vector<CrackUnit> refine(const CrackUnit& unit) const;
    // Forget what was kept for a key length (it went over the limit).
    void drop(int key_length);
    // The best kept for a key length, best first.
    std::vector<ScoredRecord> best(int key_length) const;
    // Key, plaintext, word split and score of records (rank: position + 1).
    std::vector<Candidate> describe(const std::vector<uint64_t>& records) const;

    const std::string& cipher() const { return cipher_; }

private:
    std::string          cipher_;
    const Dictionary&    dict_;
    const LanguageModel& model_;
    size_t top_, buffer_, max_bytes_;
    int    threads_;
    std::vector<std::vector<ScoredRecord>> heaps_;   // per key length: heap, worst at the front
};

// Rank the candidates of an existing index by `model` and write them to a new index (`out`
// may equal `in`).  No search is repeated; sort_chunk as in IndexOptions.  Throws
// std::runtime_error on failure.
IndexSummary rerank_index(const std::string& in, const std::string& out, const Dictionary& dict,
                          const LanguageModel& model, int threads, size_t sort_chunk = 64u << 20);

// Name of the model an index is ranked by ("zipf" for indexes without a model line, which
// can only be re-ranked).
std::string index_model_name(const std::string& path);
// The language an index was built for ("en" for indexes older than languages).
std::string index_lang(const std::string& path);


class IndexReader {
public:
    // Throws std::runtime_error if the file is missing, malformed, or was built with a
    // different dictionary or ranked by a different model (or other model tables).
    IndexReader(const std::string& path, const Dictionary& dict, const LanguageModel& model);
    ~IndexReader();
    IndexReader(const IndexReader&) = delete;
    IndexReader& operator=(const IndexReader&) = delete;

    const std::string&  cipher()  const { return cipher_; }
    const IndexSummary& summary() const { return summary_; }
    const LanguageModel& model() const { return model_; }
    const Dictionary&   dict()    const { return dict_; }

    // Candidates of ranks [first, last] (1-based, clipped to the count).
    std::vector<Candidate> range(size_t first, size_t last);
    // Rank of the candidate with this plaintext, or 0 if it is not in the index.
    size_t rank_of(const std::string& plain);

private:
    Candidate decode(size_t rank, uint64_t record) const;

    const Dictionary&    dict_;
    const LanguageModel& model_;
    FILE*             f_ = nullptr;
    std::string       cipher_;
    IndexSummary      summary_;
};
