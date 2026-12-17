// What one key length of the search costs, whole or split by key prefix: time, memory and the
// size of every DP column.  Measures how the search would fit a small machine (a phone in a
// browser) that runs it in parts.  Linux only (peak memory from /proc/self).
//
//   bin/search_cost LANG CIPHER KEY_LENGTH DEPTH [THREADS] [BUFFER]
//
// CIPHER is the ciphertext (letters of LANG's alphabet).  DEPTH 0 searches the key length
// whole; DEPTH d searches each of the A^d key prefixes of d letters in turn, freeing memory
// in between, and reports the largest part and the totals.  BUFFER is SearchOptions::buffer
// (states collected before deduplication; default 8000000).  Prints one JSON line.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <malloc.h>
#include <string>
#include <sys/resource.h>
#include <thread>
#include <vector>
#include "dp.hpp"
#include "lang.hpp"
#include "tables.hpp"

static long proc_kb(const char* field)       // VmRSS / VmHWM from /proc/self/status, in kB
{
    std::ifstream f("/proc/self/status");
    std::string line;
    const std::string want = std::string(field) + ":";
    while (std::getline(f, line))
        if (line.compare(0, want.size(), want) == 0) return std::stol(line.substr(want.size()));
    return -1;
}

static void reset_peak()                     // VmHWM := VmRSS (Linux 4.0+)
{
    malloc_trim(0);
    std::ofstream("/proc/self/clear_refs") << "5";
}

static double cpu_seconds()
{
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_stime.tv_sec + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

static std::string json_list(const std::vector<size_t>& v)
{
    std::string s = "[";
    for (size_t i = 0; i < v.size(); i++) s += (i ? "," : "") + std::to_string(v[i]);
    return s + "]";
}

int main(int argc, char** argv)
{
    if (argc < 5) {
        std::fprintf(stderr, "usage: %s LANG CIPHER KEY_LENGTH DEPTH [THREADS] [BUFFER]\n", argv[0]);
        return 2;
    }
    const Language* lang = find_language(argv[1]);
    if (!lang) { std::fprintf(stderr, "unknown language %s\n", argv[1]); return 2; }
    const int kl = std::stoi(argv[3]), depth = std::stoi(argv[4]);
    const int threads = argc > 5 ? std::stoi(argv[5]) : (int)std::thread::hardware_concurrency();
    SearchOptions opt;
    if (argc > 6) opt.buffer = std::stoull(argv[6]);

    const long rss0 = proc_kb("VmRSS");
    const Dictionary dict = load_dictionary("txt/" + lang->code + "/words.txt", {}, lang->singles, lang->alphabet);
    const std::string cipher = dict.alphabet.letters_of(argv[2]);
    const int A = dict.alphabet.size();
    const long rss_dict = proc_kb("VmRSS");

    size_t parts = 1;
    for (int i = 0; i < depth; i++) parts *= A;

    std::atomic<size_t> keys{0};
    size_t layer_bytes_max = 0, layer_bytes_sum = 0, peak_states = 0, nonempty = 0;
    long   hwm_max = 0;
    double forward = 0, backward = 0, walk = 0, part_wall_max = 0;
    std::vector<size_t> columns;             // per column: the largest over the parts
    const double cpu0 = cpu_seconds();
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t p = 0; p < parts; p++) {
        opt.prefix.clear();
        for (size_t i = 0, q = p; i < (size_t)depth; i++, q /= A) opt.prefix.push_back((int)(q % A));
        reset_peak();
        const auto tp = std::chrono::steady_clock::now();
        SearchStats st;
        const size_t found = find_keys(cipher, kl, dict, threads, SIZE_MAX,
                                       [&](const uint64_t*, size_t m){ keys += m; }, &st, opt);
        part_wall_max = std::max(part_wall_max,
                                 std::chrono::duration<double>(std::chrono::steady_clock::now() - tp).count());
        hwm_max = std::max(hwm_max, proc_kb("VmHWM"));
        layer_bytes_max = std::max(layer_bytes_max, st.layer_bytes);
        layer_bytes_sum += st.layer_bytes;
        peak_states = std::max(peak_states, st.peak_states);
        nonempty += found > 0;
        forward += st.forward_s; backward += st.backward_s; walk += st.keys_s;
        if (columns.size() < st.column_states.size()) columns.resize(st.column_states.size(), 0);
        for (size_t j = 0; j < st.column_states.size(); j++) columns[j] = std::max(columns[j], st.column_states[j]);
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double cpu = cpu_seconds() - cpu0;

    std::printf("{\"lang\":\"%s\",\"cipher\":\"%s\",\"n\":%zu,\"kl\":%d,\"depth\":%d,\"parts\":%zu,"
                "\"nonempty_parts\":%zu,\"threads\":%d,\"buffer\":%zu,\"keys\":%zu,\"wall_s\":%.3f,\"cpu_s\":%.3f,"
                "\"part_wall_max_s\":%.3f,\"forward_s\":%.3f,\"backward_s\":%.3f,\"keys_s\":%.3f,"
                "\"peak_states\":%zu,\"layer_mb_max\":%.2f,\"layer_mb_sum\":%.2f,"
                "\"dict_mb\":%.1f,\"hwm_mb\":%.1f,\"columns\":%s}\n",
                lang->code.c_str(), argv[2], cipher.size(), kl, depth, parts, nonempty, threads, opt.buffer, keys.load(),
                wall, cpu, part_wall_max, forward, backward, walk, peak_states, layer_bytes_max / 1e6,
                layer_bytes_sum / 1e6, (rss_dict - rss0) / 1024.0, hwm_max / 1024.0, json_list(columns).c_str());
    return 0;
}
