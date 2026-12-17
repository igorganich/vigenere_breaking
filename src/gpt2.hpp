#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

// ── GPT-2 small, for rescoring the best candidates ────────────────────────────
//
// A self-contained CPU implementation of OpenAI's GPT-2 (124M parameters) that reads a
// Hugging Face release as it is: model.safetensors, and vocab.json plus merges.txt or a
// tokenizer.json, in one directory (tools/get_gpt2.sh downloads them).  Models of the same
// shape for other languages (dbmdz/german-gpt2) load the same way.  It does one thing: the
// total log-probability of short texts, log P(text) = Σ log P(token | previous tokens), with
// the end-of-text token (or <s>) as the context of the first token.
//
// Results do not depend on the number of threads or on which texts share a batch: every
// value is computed in a fixed order.  Matrix products use AVX2/FMA when the build targets
// a CPU that has them, and portable C++ otherwise.

// A model can also be saved in a compact file (save_compact) and loaded from it, for the
// browser: one block of memory, the weight matrices already in panels, and optionally
// stored with 16 or 8 bits per weight (one scale per column and group of rows).  Products
// are always computed in float32: a panel of stored weights is turned into floats first.

class Gpt2 {
public:
    // True if `dir` holds the three files.
    static bool available(const std::string& dir);

    // Loads the model; throws std::runtime_error if a file is missing or malformed.
    explicit Gpt2(const std::string& dir);

    // Loads a compact file held in `blob` (its `size` bytes), which the model keeps: the
    // weight matrices are read in place.
    Gpt2(std::shared_ptr<const uint8_t> blob, size_t size);
    static std::unique_ptr<Gpt2> open_compact(const std::string& path);

    // Writes the model as a compact file with `bits` per weight (32, 16 or 8); with 16 or 8,
    // one scale per column and `group` rows (0: the whole column).  Needs a model loaded
    // from a directory or with 32 bits.  `head_bits` (0: `bits`) for the token embeddings.
    void save_compact(const std::string& path, int bits, int group, int head_bits = 0) const;

    // GPT-2 byte-level BPE token ids of `text` (UTF-8).
    std::vector<int> encode(const std::string& text) const;

    // Total log P(text) in nats for each text.
    std::vector<double> logprob(const std::vector<std::string>& texts, int threads) const;

    struct Packed {                       // a K x N weight matrix in panels of 24 columns
        int K = 0, N = 0, panels = 0;
        std::vector<float> data;          // 32 bits: [panel][k][24], zero-padded
        const float* f32 = nullptr;       //   or read in place from a compact file
        const float* weights() const { return f32 ? f32 : data.data(); }
        int bits = 32, group = 0;         // 16 or 8 bits: a scale per column and `group` rows
        const void*  q = nullptr;         //   [panel][k][24] as int16_t or int8_t
        const float* scale = nullptr;     //   [panel][k / group][24]
        std::vector<float> bias;          // [panel * 24], zero-padded (empty: no bias)
        float at(int k, int n) const;     // one weight
    };

private:
    struct Layer {
        std::vector<float> ln1_g, ln1_b, ln2_g, ln2_b;
        Packed attn, proj, fc, out;       // c_attn, attn.c_proj, mlp.c_fc, mlp.c_proj
    };

    void init_bytes();
    std::vector<double> forward(const std::vector<std::vector<int>>& seqs, int threads) const;

    int n_layer_ = 12, n_head_ = 12, n_embd_ = 768, n_vocab_ = 0, n_ctx_ = 0;
    int eot_ = 0;                                      // <|endoftext|> (or <s>): context of the first token
    std::vector<float> wpe_, lnf_g_, lnf_b_;           // position embeddings, final layer norm
    Packed head_;                                      // token embeddings, transposed: hidden -> logits
    std::vector<Layer> layers_;
    std::shared_ptr<const uint8_t> blob_;              // a compact file the weights are read from

    std::unordered_map<std::string, int> vocab_;       // byte-level token -> id
    std::unordered_map<std::string, int> merge_rank_;  // "a b" -> merge priority
    std::string byte_symbol_[256];                     // byte -> its UTF-8 symbol
};
