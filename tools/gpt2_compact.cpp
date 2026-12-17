// Writes a GPT-2 as a compact file for the browser (wasm/), and measures what storing the
// weights with fewer bits does to the rescoring.
//
//   bin/gpt2_compact pack DIR OUT BITS [GROUP [HEAD_BITS]]
//       DIR: a Hugging Face GPT-2 (models/gpt2); BITS: 32, 16 or 8; GROUP: rows per scale
//       (0, the default: one scale per column); HEAD_BITS: for the token embeddings
//       (default BITS)
//   bin/gpt2_compact compare DIR COMPACT LM_FILE... [--threads N] [--alphabet A]
//       Scores the sentences of native rescorings (<index>.lm, from `vigenere rescore`) with
//       the float32 model and with COMPACT, and reports the differences in log P and in the
//       order by score (log P - key length * ln A): every pair of candidates the two put in
//       opposite order, and the largest float32 score gap among them.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include "gpt2.hpp"

namespace {

double seconds_since(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

struct Row { size_t trigram_rank; std::string key, sentence; };

std::vector<Row> read_lm(const std::string& path)
{
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open " + path);
    std::string line;
    while (std::getline(f, line) && line != "end") {}
    std::vector<Row> rows;
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        const size_t a = line.find('\t'), b = line.find('\t', a + 1), c = line.find('\t', b + 1);
        if (c == std::string::npos) throw std::runtime_error(path + ": bad line: " + line);
        rows.push_back({std::stoul(line.substr(0, a)), line.substr(a + 1, b - a - 1), line.substr(c + 1)});
    }
    return rows;
}

int compare(int argc, char** argv)
{
    int threads = (int)std::max(1u, std::thread::hardware_concurrency());
    double A = 26;
    std::vector<std::string> files;
    for (int i = 4; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--threads" && i + 1 < argc) threads = std::stoi(argv[++i]);
        else if (a == "--alphabet" && i + 1 < argc) A = std::stod(argv[++i]);
        else files.push_back(a);
    }
    auto t0 = std::chrono::steady_clock::now();
    const Gpt2 ref(argv[2]);
    const double ref_load = seconds_since(t0);
    t0 = std::chrono::steady_clock::now();
    const auto lm = Gpt2::open_compact(argv[3]);
    std::printf("loaded: float32 %.1f s, compact %.1f s\n", ref_load, seconds_since(t0));

    int bad = 0;
    for (const auto& file : files) {
        const auto rows = read_lm(file);
        std::vector<std::string> texts;
        for (const auto& r : rows) texts.push_back(r.sentence);
        t0 = std::chrono::steady_clock::now();
        const auto a = ref.logprob(texts, threads);
        const double ta = seconds_since(t0);
        t0 = std::chrono::steady_clock::now();
        const auto b = lm->logprob(texts, threads);
        const double tb = seconds_since(t0);

        const size_t n = rows.size();
        std::vector<double> sa(n), sb(n);
        double worst = 0, sum = 0;
        for (size_t i = 0; i < n; i++) {
            size_t letters = 0;                         // UTF-8 characters of the key
            for (unsigned char ch : rows[i].key) letters += (ch & 0xC0) != 0x80;
            const double pen = (double)letters * std::log(A);
            sa[i] = a[i] - pen; sb[i] = b[i] - pen;
            worst = std::max(worst, std::fabs(a[i] - b[i]));
            sum += std::fabs(a[i] - b[i]);
        }
        // Pairs in opposite order (ties by trigram rank, as the rescoring sorts).
        auto before = [&](const std::vector<double>& s, size_t i, size_t j) {
            return s[i] != s[j] ? s[i] > s[j] : rows[i].trigram_rank < rows[j].trigram_rank;
        };
        size_t flipped = 0;
        double widest = 0;
        for (size_t i = 0; i < n; i++)
            for (size_t j = i + 1; j < n; j++)
                if (before(sa, i, j) != before(sb, i, j)) { flipped++; widest = std::max(widest, std::fabs(sa[i] - sa[j])); }
        auto best = [&](const std::vector<double>& s) {
            size_t k = 0;
            for (size_t i = 1; i < n; i++) if (before(s, i, k)) k = i;
            return k;
        };
        const bool same_first = best(sa) == best(sb);
        if (!same_first) bad++;
        std::printf("%s: %zu sentences\n  log P: largest difference %.4f nats, mean %.4f\n"
                    "  order: %zu of %zu pairs flipped, float32 gap of a flipped pair at most %.4f nats; first %s\n"
                    "  time: float32 %.1f s, compact %.1f s (%d threads)\n",
                    file.c_str(), n, worst, sum / (double)n, flipped, n * (n - 1) / 2, widest,
                    same_first ? "the same" : "DIFFERENT", ta, tb, threads);
    }
    return bad ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string cmd = argc > 1 ? argv[1] : "";
        if (cmd == "pack" && argc >= 5) {
            const Gpt2 lm(argv[2]);
            const int bits = std::stoi(argv[4]), group = argc > 5 ? std::stoi(argv[5]) : 0;
            const int head_bits = argc > 6 ? std::stoi(argv[6]) : 0;
            lm.save_compact(argv[3], bits, group, head_bits);
            std::ifstream f(argv[3], std::ios::binary | std::ios::ate);
            std::printf("wrote %s: %.1f MB\n", argv[3], (double)f.tellg() / 1e6);
            return 0;
        }
        if (cmd == "compare" && argc >= 5) return compare(argc, argv);
        std::fprintf(stderr, "usage: %s pack DIR OUT BITS [GROUP [HEAD_BITS]]\n"
                             "       %s compare DIR COMPACT LM_FILE... [--threads N] [--alphabet A]\n", argv[0], argv[0]);
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
