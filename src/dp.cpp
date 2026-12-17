#include "dp.hpp"
#include "cipher.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <mutex>
#include <new>
#include <type_traits>
#include <thread>

// ── Column DP over key letters ────────────────────────────────────────────────
//
// For key length kl the plaintext is cut into tracks of kl letters (t = 0..T-1).  Key
// letter j fixes the plaintext letter at offset j of every track, so the search goes column
// by column, j = 0..kl-1, choosing one key letter per column.  Each track runs the word
// recognizer on its own letters.  After column j the rest of the search depends only on
// where each track is inside its current word, not on the key letters that got it there,
// so the states of a column are deduplicated: countless key prefixes collapse into one
// state and the search never repeats work.
//
// Per-track state:
//   N mode, trie node u      inside a word that started in this track (u = 0: at a boundary)
//   S mode, suffix node v    reading the tail of a word that started in an earlier track
//   pending                  set when an S-mode tail was closed: the tail's suffix node,
//                            checked at the end against the head the previous track left
// Words spanning track boundaries are verified once all columns are done (accept()).
//
// Each column is stored compactly (Layer: 8 bytes per state).
//
// Keys are then read off by walking the columns again, keeping only states that can still
// reach an accepted end and carrying, for each key prefix, the set of states it can be in;
// so every key comes out exactly once.

uint64_t pack_key(const std::string& key, int alpha)
{
    uint64_t code = 0, p = 1;
    for (char c : key) { code += (uint64_t)letter_index(c) * p; p *= alpha; }
    return code;
}

std::string unpack_key(uint64_t code, int key_len, int alpha)
{
    std::string k(key_len, 'a');
    for (int i = 0; i < key_len; i++) { k[i] = letter_char((int)(code % alpha)); code /= alpha; }
    return k;
}

void parallel_for(size_t n, int threads, const std::function<void(size_t)>& fn)
{
    if (threads <= 1 || n < 2) { for (size_t i = 0; i < n; i++) fn(i); return; }
    std::atomic<size_t> next{0};
    const size_t chunk = std::max<size_t>(1, n / ((size_t)threads * 64));
    std::vector<std::thread> pool;
    std::exception_ptr error;      // the first exception of a worker (out of memory, disk full)
    std::mutex error_mu;
    for (int t = 0; t < threads; t++) pool.emplace_back([&]{
        try {
            for (size_t lo; (lo = next.fetch_add(chunk)) < n; )
                for (size_t i = lo; i < std::min(n, lo + chunk); i++) fn(i);
        } catch (...) {
            std::lock_guard<std::mutex> lock(error_mu);
            if (!error) error = std::current_exception();
            next = n;              // the other workers stop at their next chunk
        }
    });
    for (auto& th : pool) th.join();
    if (error) std::rethrow_exception(error);    // in the caller's thread, where it can be caught
}

namespace {

// Packed track state: mode (1 bit) | node (22 bits) | pending + 1 (22 bits)
enum Mode : uint64_t { N = 0, S = 1 };
inline uint64_t pack(uint64_t mode, uint64_t node, int64_t pend) {
    return mode | (node << 1) | ((uint64_t)(pend + 1) << 23);
}
inline uint64_t mode_of(uint64_t s) { return s & 1; }
inline int      node_of(uint64_t s) { return (int)((s >> 1) & ((1u << 22) - 1)); }
inline int      pend_of(uint64_t s) { return (int)(s >> 23) - 1; }

struct Problem {
    const std::string& cipher;
    const Dictionary&  dict;
    int                n, kl, T;
    std::vector<int>   len;   // letters per track
    int                A;     // alphabet size
    std::vector<int>   prefix;   // fixed key letters of the first columns (find_keys)
    size_t             buffer;   // states collected before deduplication (SearchOptions)
    size_t             max_bytes;   // memory the stored columns may take, 0: no limit
    bool allowed(int j, int k) const { return j >= (int)prefix.size() || prefix[j] == k; }
};

double seconds_since(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// Successors of one track state after reading letter x (0..2 of them).
inline int advance(const Dictionary& d, uint64_t s, int x, uint64_t out[2])
{
    const int u = node_of(s), pend = pend_of(s);
    int k = 0;
    if (mode_of(s) == N) {
        int v = d.trie.child(u, x);
        if (v < 0) return 0;
        out[k++] = pack(N, v, pend);
        if (d.trie.mark[v]) out[k++] = pack(N, 0, pend);       // end the word here
    } else {
        int v = d.suffixes.child(u, x);
        if (v < 0) return 0;
        out[k++] = pack(S, v, -1);
        if (d.suffixes.mark[v]) out[k++] = pack(N, 0, v);      // close the tail here
    }
    return k;
}

template <int M> using State = std::array<uint64_t, M>;

// Words spanning track boundaries: verify the chain left to right.
template <int M>
bool accept(const Problem& P, const State<M>& st)
{
    std::string acc;   // open word carried across the boundary ("" = at a word boundary)
    for (int t = 0; t < P.T; t++) {
        const uint64_t s = st[t];
        const int  node = node_of(s), pend = pend_of(s);
        const bool started_tail = mode_of(s) == S || pend >= 0;
        if (t == 0 && started_tail) return false;
        if (!started_tail) {
            if (!acc.empty()) return false;              // previous word left unfinished
            acc = node == 0 ? "" : P.dict.trie.str(node);
            continue;
        }
        if (acc.empty()) return false;                   // tail with no head
        if (mode_of(s) == S) {                           // whole track is inside one word
            acc += P.dict.suffixes.str(node);
            continue;
        }
        if (!P.dict.words.count(acc + P.dict.suffixes.str(pend))) return false;
        acc = node == 0 ? "" : P.dict.trie.str(node);
    }
    return acc.empty();
}

template <int M, class F>
void successors(const Problem& P, const State<M>& s, int j, int key, F&& emit)
{
    uint64_t opt[M][2];
    int      cnt[M];
    for (int t = 0; t < P.T; t++) {
        if (j >= P.len[t]) { opt[t][0] = s[t]; cnt[t] = 1; continue; }   // track finished
        int x = (letter_index(P.cipher[t * P.kl + j]) - key + P.A) % P.A;
        if ((cnt[t] = advance(P.dict, s[t], x, opt[t])) == 0) return;
    }
    // Every combination of the tracks' options, the last track varying fastest.
    const int last = P.T - 1;
    const bool last_ends = j == P.len[last] - 1;    // the last track ends at this column
    int pick[M] = {};
    State<M> out{};
    for (int t = 0; t < P.T; t++) out[t] = opt[t][0];
    for (;;) {
        // a track that ends must stop at a word boundary
        if (!last_ends || (mode_of(out[last]) == N && node_of(out[last]) == 0)) emit(out);
        int t = last;
        while (t >= 0 && ++pick[t] == cnt[t]) { pick[t] = 0; out[t] = opt[t][0]; t--; }
        if (t < 0) return;
        out[t] = opt[t][pick[t]];
    }
}

template <int M>
std::vector<State<M>> initial_states(const Problem& P)
{
    std::vector<State<M>> init;
    State<M> s{};
    s[0] = pack(N, 0, -1);
    std::function<void(int)> rec = [&](int t) {
        if (t == P.T) { init.push_back(s); return; }
        s[t] = pack(N, 0, -1); rec(t + 1);   // track starts at a word boundary
        s[t] = pack(S, 0, -1); rec(t + 1);   // track starts inside a word
    };
    rec(1);
    return init;
}

static constexpr size_t SINK_BATCH = 1 << 16;   // keys handed to the sink at a time

// One column's distinct states, stored compactly.  A state is a tuple of track states, but
// each track takes far fewer distinct values in a column than there are tuples, so a state
// is stored as one 64-bit code: the index of each track's state in that track's sorted
// table, packed `bits[t]` wide.  Codes are kept sorted, so a state's position in the column
// is a binary search.  This takes 8 bytes per state instead of 8 per track.  With 4-5
// tracks (key lengths 5-8, small columns) the codes can need more than 64 bits; they are
// 128 bits wide there.
__extension__ typedef unsigned __int128 uint128;
template <int M>
using Code = std::conditional_t<(M <= 3), uint64_t, uint128>;

template <int M>
struct Layer {
    static constexpr int BITS = sizeof(Code<M>) * 8;
    std::vector<Code<M>>                  codes;   // sorted, unique
    std::array<std::vector<uint64_t>, M>  track;   // per track: its distinct states, sorted
    std::array<int, M>                    shift{};

    // Fix the per-track tables (sorted, unique) and the bit layout.  Throws std::bad_alloc
    // (reported as out of memory) if the codes would not fit in BITS bits.
    void set_tracks(std::array<std::vector<uint64_t>, M> tables, int T) {
        track = std::move(tables);
        int pos = 0;
        for (int t = T - 1; t >= 0; t--) {
            shift[t] = pos;
            int b = 1;
            while (b < 63 && (uint64_t{1} << b) < track[t].size()) b++;
            pos += b;
        }
        if (pos > BITS) throw std::bad_alloc();
    }
    // The code of state s, or NONE if a track state is not in its table.
    static constexpr Code<M> NONE = ~Code<M>{0};
    Code<M> encode(const State<M>& s, int T) const {
        Code<M> c = 0;
        for (int t = 0; t < T; t++) {
            auto it = std::lower_bound(track[t].begin(), track[t].end(), s[t]);
            if (it == track[t].end() || *it != s[t]) return NONE;
            c |= (Code<M>)(it - track[t].begin()) << shift[t];
        }
        return c;
    }
    State<M> decode(Code<M> c, int T) const {
        State<M> s{};
        for (int t = 0; t < T; t++) {
            const int width = (t == 0 ? BITS : shift[t - 1]) - shift[t];
            const Code<M> mask = width >= BITS ? ~Code<M>{0} : (Code<M>{1} << width) - 1;
            s[t] = track[t][(size_t)((c >> shift[t]) & mask)];
        }
        return s;
    }
    // Position of state s in the column, or -1.
    long find(const State<M>& s, int T) const {
        const Code<M> c = encode(s, T);
        if (c == NONE) return -1;
        auto it = std::lower_bound(codes.begin(), codes.end(), c);
        return (it != codes.end() && *it == c) ? (long)(it - codes.begin()) : -1L;
    }
    State<M> at(size_t i, int T) const { return decode(codes[i], T); }
    size_t   size() const { return codes.size(); }
};

// Thrown by SortedSet when it would outgrow its capacity limit.
struct TooBig {};

// Sorted, unique values, collected in batches of at most `batch` new values: a full batch is
// sorted, deduplicated and merged into the values so far from the back, so the extra memory
// is one batch, not a copy of the whole set.  The storage grows by a quarter at a time, and
// never beyond `max_values` (raw values, duplicates of the current batch included): past it,
// add() throws TooBig, before the memory is taken.
template <class V>
class SortedSet {
public:
    explicit SortedSet(size_t batch, size_t max_values = SIZE_MAX)
        : batch_(std::max<size_t>(batch, 16)), max_(max_values) {}
    void add(V x) {
        if (v_.size() == v_.capacity()) {
            compact();                                  // make room from the batch first
            if (v_.size() == v_.capacity()) {
                if (v_.capacity() >= max_) throw TooBig{};
                v_.reserve(std::min(max_, v_.size() + std::max(batch_, v_.size() / 4)));
            }
        }
        v_.push_back(x);
        if (v_.size() - clean_ >= batch_) compact();
    }
    std::vector<V> take() {
        compact();
        std::vector<V>().swap(tmp_);
        if (v_.capacity() - v_.size() > v_.size() / 2) v_.shrink_to_fit();   // a copy: only if it saves much
        return std::move(v_);
    }
private:
    void compact() {
        if (v_.size() == clean_) return;
        std::sort(v_.begin() + clean_, v_.end());
        tmp_.assign(v_.begin() + clean_, std::unique(v_.begin() + clean_, v_.end()));
        v_.resize(clean_ + tmp_.size());
        // merge the old values [0, clean_) and the batch from the back, into v_
        size_t i = clean_, j = tmp_.size(), k = v_.size();
        while (j > 0) v_[--k] = (i > 0 && v_[i - 1] > tmp_[j - 1]) ? v_[--i] : tmp_[--j];
        v_.erase(std::unique(v_.begin(), v_.end()), v_.end());
        clean_ = v_.size();
        tmp_.clear();
    }
    size_t         batch_, max_;
    std::vector<V> v_, tmp_;
    size_t         clean_ = 0;
};

// Memory of a stored column: its codes, their live sets and the track tables.
template <int M, class Mask>
size_t column_bytes(const Layer<M>& l, int T)
{
    size_t b = l.codes.size() * (sizeof(Code<M>) + sizeof(Mask));
    for (int t = 0; t < T; t++) b += l.track[t].size() * sizeof(uint64_t);
    return b;
}

template <int M, class Mask>
size_t column_dp(const Problem& P, int threads, size_t limit, const KeySink& sink, SearchStats* stats)
{
    const int T = P.T;
    auto t0 = std::chrono::steady_clock::now();

    // Forward: the distinct states after each column.  Each column is built in two passes
    // over the successors of the previous one: the first collects each track's distinct
    // states (the tables of the compact codes), the second the distinct codes.
    std::vector<Layer<M>> layers(1);
    {
        const auto init = initial_states<M>(P);
        std::array<std::vector<uint64_t>, M> tables;
        for (int t = 0; t < T; t++) {
            for (const auto& s : init) tables[t].push_back(s[t]);
            std::sort(tables[t].begin(), tables[t].end());
            tables[t].erase(std::unique(tables[t].begin(), tables[t].end()), tables[t].end());
        }
        layers[0].set_tracks(std::move(tables), T);
        for (const auto& s : init) layers[0].codes.push_back(layers[0].encode(s, T));
        std::sort(layers[0].codes.begin(), layers[0].codes.end());
        layers[0].codes.erase(std::unique(layers[0].codes.begin(), layers[0].codes.end()), layers[0].codes.end());
    }
    for (int j = 0; j < P.kl; j++) {
        const Layer<M>& prev = layers.back();
        auto each_successor = [&](auto&& fn) {
            for (size_t i = 0; i < prev.size(); i++) {
                const State<M> s = prev.at(i, T);
                for (int k = 0; k < P.A; k++) if (P.allowed(j, k)) successors<M>(P, s, j, k, fn);
            }
        };
        Layer<M> next;
        {
            // the tracks' sets are filled together: they share the buffer
            std::vector<SortedSet<uint64_t>> per_track(T, SortedSet<uint64_t>(P.buffer / T));
            each_successor([&](const State<M>& o){ for (int t = 0; t < T; t++) per_track[t].add(o[t]); });
            std::array<std::vector<uint64_t>, M> tables;
            for (int t = 0; t < T; t++) tables[t] = per_track[t].take();
            next.set_tracks(std::move(tables), T);
        }
        {
            // With a memory limit, the codes may only take what the stored columns and this
            // column's track tables leave of it (counting their live sets to come).
            size_t max_codes = SIZE_MAX;
            if (P.max_bytes) {
                size_t used = 0;
                for (const auto& l : layers) used += column_bytes<M, Mask>(l, T);
                for (int t = 0; t < T; t++) used += next.track[t].size() * sizeof(uint64_t);
                const size_t room = P.max_bytes - std::min(P.max_bytes, used);
                max_codes = room / (sizeof(Code<M>) + sizeof(Mask));
            }
            SortedSet<Code<M>> codes(std::min(P.buffer, std::max<size_t>(max_codes / 4, 16)), max_codes);
            try {
                each_successor([&](const State<M>& o){ codes.add(next.encode(o, T)); });
            } catch (const TooBig&) {
                if (stats) { stats->too_big = true; stats->forward_s = seconds_since(t0); }
                return 0;
            }
            next.codes = codes.take();
        }
        if (stats) {
            stats->peak_states = std::max(stats->peak_states, next.size());
            stats->column_states.push_back(next.size());
        }
        if (next.size() == 0) return 0;
        layers.push_back(std::move(next));
        if (P.max_bytes) {
            size_t bytes = 0;
            for (const auto& l : layers) bytes += column_bytes<M, Mask>(l, T);
            if (bytes > P.max_bytes) {
                if (stats) { stats->too_big = true; stats->forward_s = seconds_since(t0); }
                return 0;
            }
        }
    }
    if (stats) {
        for (const auto& l : layers) stats->layer_bytes += column_bytes<M, Mask>(l, T);
        stats->forward_s = seconds_since(t0);
        t0 = std::chrono::steady_clock::now();
    }

    // Backward: for each state, the letters of the next key letter that lead to a state that
    // can still reach an accepted end (bit k: letter k).  A state is live if its set is not
    // empty; in the last column, if it is accepted.  The sets let the walk below skip dead
    // letters, and read the last key letter straight off them.
    const int L = P.kl;
    auto index = [&](int j, const State<M>& s) { return layers[j].find(s, T); };
    std::vector<char> accepted(layers[L].size());
    parallel_for(layers[L].size(), threads, [&](size_t i){ accepted[i] = accept<M>(P, layers[L].at(i, T)); });
    std::vector<std::vector<Mask>> next_ok(L);
    auto live = [&](int j, long x) { return j == L ? accepted[x] != 0 : next_ok[j][x] != 0; };
    for (int j = L - 1; j >= 0; j--) {
        next_ok[j].assign(layers[j].size(), 0);
        parallel_for(layers[j].size(), threads, [&](size_t i){
            const State<M> s = layers[j].at(i, T);
            Mask m = 0;
            for (int k = 0; k < P.A; k++) {
                if (!P.allowed(j, k)) continue;
                successors<M>(P, s, j, k, [&](const State<M>& o){
                    if ((m >> k) & 1) return;
                    const long x = index(j + 1, o);
                    if (x >= 0 && live(j + 1, x)) m |= Mask{1} << k;
                });
            }
            next_ok[j][i] = m;
        });
    }
    if (stats) {
        stats->backward_s = seconds_since(t0);
        t0 = std::chrono::steady_clock::now();
    }

    // Keys: walk key prefixes carrying the set of live states each prefix can be in.  The
    // prefixes are first expanded breadth first into enough tasks for all threads; each task
    // hands its keys to the sink in batches.
    struct Task { int j; uint64_t code; std::vector<long> set; };
    std::vector<Task> tasks(1, Task{0, 0, {}});
    for (size_t i = 0; i < layers[0].size(); i++) if (next_ok[0][i]) tasks[0].set.push_back((long)i);
    if (tasks[0].set.empty()) return 0;
    uint64_t powA[13] = {1};
    for (int i = 1; i <= 12; i++) powA[i] = powA[i - 1] * P.A;

    // The prefixes one letter longer than t, each with its set of states.
    auto expand = [&](const Task& t, auto&& fn) {
        Mask any = 0;
        for (long i : t.set) any |= next_ok[t.j][i];
        std::vector<long> nx;
        for (int k = 0; k < P.A; k++) {
            if (!((any >> k) & 1)) continue;
            nx.clear();
            for (long i : t.set) {
                if (!((next_ok[t.j][i] >> k) & 1)) continue;
                successors<M>(P, layers[t.j].at(i, T), t.j, k, [&](const State<M>& o){
                    const long x = index(t.j + 1, o);
                    if (x >= 0 && live(t.j + 1, x)) nx.push_back(x);
                });
            }
            std::sort(nx.begin(), nx.end());
            nx.erase(std::unique(nx.begin(), nx.end()), nx.end());
            if (!fn(k, nx)) return;
        }
    };
    const size_t want_tasks = (size_t)std::max(1, threads) * 64;
    while (tasks.size() < want_tasks && tasks[0].j < L - 1) {
        std::vector<Task> wider;
        for (const auto& t : tasks)
            expand(t, [&](int k, const std::vector<long>& nx){
                wider.push_back(Task{t.j + 1, t.code + (uint64_t)k * powA[t.j], nx});
                return true;
            });
        tasks.swap(wider);
    }

    std::atomic<size_t> found{0};
    std::atomic<bool>   over{false};
    std::function<void(const Task&, std::vector<uint64_t>&)> walk = [&](const Task& t, std::vector<uint64_t>& out) {
        if (t.j == L - 1) {                 // the last key letter: read off the live sets
            Mask any = 0;
            for (long i : t.set) any |= next_ok[t.j][i];
            for (int k = 0; k < P.A; k++) {
                if (!((any >> k) & 1)) continue;
                out.push_back(t.code + (uint64_t)k * powA[t.j]);
                if (++found > limit) { over = true; return; }
                if (out.size() == SINK_BATCH) { sink(out.data(), out.size()); out.clear(); }
            }
            return;
        }
        expand(t, [&](int k, const std::vector<long>& nx){
            walk(Task{t.j + 1, t.code + (uint64_t)k * powA[t.j], nx}, out);
            return !over;
        });
    };
    parallel_for(tasks.size(), threads, [&](size_t i){
        if (over) return;
        std::vector<uint64_t> out;
        out.reserve(SINK_BATCH);
        walk(tasks[i], out);
        if (!over && !out.empty()) sink(out.data(), out.size());
    });
    if (stats) stats->keys_s = seconds_since(t0);
    if (over) {
        if (stats) stats->over_limit = true;
        return 0;
    }
    return found;
}

// The live sets need one bit per letter: 32 bits for up to 32 letters, else 64.
template <int M>
size_t run(const Problem& P, int threads, size_t limit, const KeySink& sink, SearchStats* stats)
{
    return P.A <= 32 ? column_dp<M, uint32_t>(P, threads, limit, sink, stats)
                     : column_dp<M, uint64_t>(P, threads, limit, sink, stats);
}

// Short keys split the text into many tracks (2^(T-1) start states) but have a tiny key
// space, so a brute force over all keys is exact and fast.
size_t brute_force(const std::string& cipher, int kl, const Dictionary& d, int threads, size_t limit,
                   const KeySink& sink, SearchStats* stats, const std::vector<int>& prefix)
{
    uint64_t total = 1;
    const int A = d.alphabet.size();
    for (int i = 0; i < kl; i++) total *= A;
    const int n = (int)cipher.size();
    std::vector<char> ok(total, 0);
    parallel_for(total, threads, [&](size_t code){
        uint64_t c = code;
        for (int x : prefix) { if ((int)(c % A) != x) return; c /= A; }
        std::string key = unpack_key(code, kl, A), plain = vig_decrypt(cipher, key, A);
        std::vector<char> reach(n + 1, 0);
        reach[0] = 1;
        for (int i = 0; i < n; i++) {
            if (!reach[i]) continue;
            int u = 0;
            for (int e = i; e < n; e++) {
                if ((u = d.trie.child(u, letter_index(plain[e]))) < 0) break;
                if (d.trie.mark[u]) reach[e + 1] = 1;
            }
        }
        ok[code] = reach[n];
    });
    std::vector<uint64_t> keys;
    for (uint64_t c = 0; c < total; c++) if (ok[c]) keys.push_back(c);
    if (keys.size() > limit) {
        if (stats) stats->over_limit = true;
        return 0;
    }
    for (size_t i = 0; i < keys.size(); i += SINK_BATCH)
        sink(keys.data() + i, std::min(SINK_BATCH, keys.size() - i));
    return keys.size();
}

} // namespace

size_t find_keys(const std::string& cipher, int key_len, const Dictionary& dict, int threads,
                 size_t limit, const KeySink& sink, SearchStats* stats, const SearchOptions& opt)
{
    const std::vector<int>& prefix = opt.prefix;
    const int n = (int)cipher.size();
    if ((int)prefix.size() > key_len) throw std::invalid_argument("key prefix longer than the key");
    if (key_len <= 4)     // at most 33^4 = 1.2 million keys
        return brute_force(cipher, key_len, dict, threads, limit, sink, stats, prefix);
    Problem P{cipher, dict, n, key_len, (n + key_len - 1) / key_len, {}, dict.alphabet.size(), prefix,
              std::max<size_t>(opt.buffer, 1024), opt.max_bytes};
    for (int t = 0; t < P.T; t++) P.len.push_back(std::min(key_len, n - t * key_len));
    switch (P.T) {                       // n <= 25 and key_len >= 5: 2..5 tracks
        case 2:  return run<2>(P, threads, limit, sink, stats);
        case 3:  return run<3>(P, threads, limit, sink, stats);
        case 4:  return run<4>(P, threads, limit, sink, stats);
        default: return run<5>(P, threads, limit, sink, stats);
    }
}

std::vector<uint64_t> find_keys(const std::string& cipher, int key_len, const Dictionary& dict,
                                int threads, size_t limit, SearchStats* stats, const SearchOptions& opt)
{
    std::vector<uint64_t> keys;
    std::mutex mu;
    SearchStats st;
    find_keys(cipher, key_len, dict, threads, limit, [&](const uint64_t* k, size_t n){
        std::lock_guard<std::mutex> lock(mu);
        keys.insert(keys.end(), k, k + n);
    }, &st, opt);
    if (stats) *stats = st;
    if (st.over_limit) keys.clear();
    return keys;
}
