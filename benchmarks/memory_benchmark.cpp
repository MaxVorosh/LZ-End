#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <vector>

#include "compute_lzend.hpp"
#include "huffman_coder/huffman_shaped_wavelet_tree.hpp"
#include "utils/elias_fano_coder.hpp"
#include "utils/phrase_types.hpp"
#include "zstd_block_compressor.hpp"

// ---------------------------------------------------------------------------
// Allocation accounting.
//
// Global operator new/delete are replaced with a wrapper that stores the
// requested size and the original malloc pointer in a small header placed
// immediately before the (16-byte aligned) block returned to the caller.
// While g_counting is true the outstanding byte total (g_outstanding) and its
// peak (g_peak) are tracked, so the benchmark can report the real memory
// retained by the encoded structures regardless of their internal layout.
// ---------------------------------------------------------------------------
namespace {

constexpr std::size_t kAlign = alignof(std::max_align_t);
constexpr std::size_t kHeader = 2 * sizeof(void*);

bool g_counting = false;
std::size_t g_outstanding = 0;
std::size_t g_peak = 0;

void* AccountedAlloc(std::size_t size) {
  std::size_t total = size + kHeader + kAlign;
  unsigned char* raw = static_cast<unsigned char*>(std::malloc(total));
  if (!raw) throw std::bad_alloc();
  std::uintptr_t start = reinterpret_cast<std::uintptr_t>(raw) + kHeader;
  std::uintptr_t aligned =
      (start + kAlign - 1) & ~static_cast<std::uintptr_t>(kAlign - 1);
  *reinterpret_cast<void**>(aligned - sizeof(void*)) = raw;
  *reinterpret_cast<std::size_t*>(aligned - kHeader) = size;
  if (g_counting) {
    g_outstanding += size;
    if (g_outstanding > g_peak) g_peak = g_outstanding;
  }
  return reinterpret_cast<void*>(aligned);
}

void AccountedFree(void* ptr) noexcept {
  if (!ptr) return;
  std::uintptr_t a = reinterpret_cast<std::uintptr_t>(ptr);
  void* raw = *reinterpret_cast<void**>(a - sizeof(void*));
  std::size_t size = *reinterpret_cast<std::size_t*>(a - kHeader);
  if (g_counting) g_outstanding -= size;
  std::free(raw);
}

}  // namespace

void* operator new(std::size_t s) { return AccountedAlloc(s); }
void* operator new[](std::size_t s) { return AccountedAlloc(s); }
void operator delete(void* p) noexcept { AccountedFree(p); }
void operator delete[](void* p) noexcept { AccountedFree(p); }
void operator delete(void* p, std::size_t) noexcept { AccountedFree(p); }
void operator delete[](void* p, std::size_t) noexcept { AccountedFree(p); }

namespace {

// ------------------------- text generators ---------------------------------

struct Rng {
  std::uint64_t state;
  std::uint64_t Next() {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return state >> 33;
  }
};

// Random printable ASCII text (letters, digits, spaces, punctuation).
std::vector<std::uint8_t> RandomText(std::size_t len, std::uint64_t seed) {
  static const char kAlphabet[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 "
      ".,;:!?()-";
  const std::size_t n = sizeof(kAlphabet) - 1;
  Rng rng{seed};
  std::vector<std::uint8_t> text(len);
  for (std::size_t i = 0; i < len; ++i) {
    text[i] = static_cast<std::uint8_t>(kAlphabet[rng.Next() % n]);
  }
  return text;
}

// Text built from a small set of words that repeat over and over.
std::vector<std::uint8_t> RepeatingWordsText(std::size_t len) {
  static const char* kWords[] = {"the",  "quick", "brown", "fox",
                                 "jumps", "over",  "lazy",  "dog"};
  const std::size_t kWordCount = sizeof(kWords) / sizeof(kWords[0]);
  std::vector<std::uint8_t> text;
  text.reserve(len + 16);
  std::size_t w = 0;
  while (text.size() < len) {
    const char* word = kWords[w % kWordCount];
    text.insert(text.end(), word, word + std::strlen(word));
    text.push_back(' ');
    ++w;
  }
  text.resize(len);
  return text;
}

// Reads a Wikipedia article from disk and tiles it up to the requested length.
bool WikipediaText(std::size_t len, std::vector<std::uint8_t>& out) {
  const char* path = "benchmarks/wikipedia.txt";
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return false;
  std::streamsize size = in.tellg();
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> base(static_cast<std::size_t>(size));
  if (size > 0) in.read(reinterpret_cast<char*>(base.data()), size);
  if (base.empty()) return false;

  out.clear();
  out.reserve(len + base.size());
  while (out.size() < len) {
    out.insert(out.end(), base.begin(), base.end());
  }
  out.resize(len);
  return true;
}

// Collects every source file of the project into a single text buffer.
std::vector<std::uint8_t> CollectProjectSources() {
  namespace fs = std::filesystem;
  std::vector<std::uint8_t> out;

  auto append_file = [&](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return;
    std::string data((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    std::string header = "\n// ===== " + p.generic_string() + " =====\n";
    out.insert(out.end(), header.begin(), header.end());
    out.insert(out.end(), data.begin(), data.end());
  };

  const char* roots[] = {"include", "src", "tests", "benchmarks"};
  for (const char* root : roots) {
    std::error_code ec;
    fs::recursive_directory_iterator it(root, ec);
    fs::recursive_directory_iterator end;
    if (ec) {
      ec.clear();
      continue;
    }
    for (; it != end; it.increment(ec)) {
      if (ec) {
        ec.clear();
        continue;
      }
      std::error_code fec;
      if (!it->is_regular_file(fec)) continue;
      const std::string ext = it->path().extension().string();
      if (ext == ".hpp" || ext == ".cpp" || ext == ".h" || ext == ".c") {
        append_file(it->path());
      }
    }
  }
  append_file("Makefile");
  append_file("AGENTS.md");
  return out;
}

// ------------------------- encoding + measurement --------------------------

// Builds an LZ-End parsing of the given text using the external toolkit.
PhraseVector BuildParsing(const std::vector<std::uint8_t>& input) {
  typedef lzend_phrase<std::uint8_t, std::uint64_t, std::uint64_t> U8Phrase;
  typedef space_efficient_vector<U8Phrase> U8Vector;

  std::vector<std::uint8_t> text = input;  // compute_lzend takes a mutable buffer
  U8Vector parsing;
  compute_lzend<std::uint8_t, std::uint64_t>(text.data(),
                                             static_cast<std::uint64_t>(text.size()),
                                             &parsing);

  PhraseVector out;
  for (std::uint64_t i = 0; i < parsing.size(); ++i) {
    Phrase p;
    p.m_char = static_cast<char>(parsing[i].m_char);
    p.m_link = parsing[i].m_link;
    p.m_len = parsing[i].m_len;
    out.push_back(p);
  }
  return out;
}

std::vector<std::uint8_t> CharExtractor(const Phrase& p) {
  return {static_cast<std::uint8_t>(p.m_char)};
}

std::vector<std::uint8_t> LinkExtractor(const Phrase& p) {
  std::vector<std::uint8_t> bytes(sizeof(std::uint64_t));
  std::memcpy(bytes.data(), &p.m_link, sizeof(std::uint64_t));
  return bytes;
}

// Exponent part of the split link: the largest power of two not exceeding the
// link, i.e. floor(log2(link)).  Stored in its own wavelet tree.
std::vector<std::uint8_t> LinkExponentExtractor(const Phrase& p) {
  std::uint64_t link = p.m_link;
  int exp = link ? (63 - __builtin_clzll(link)) : 0;
  return {static_cast<std::uint8_t>(exp)};
}

// Remainder part of the split link: link - 2^exponent, stored using the
// minimal number of bytes (ceil(exponent / 8)).  Stored in its own wavelet tree.
std::vector<std::uint8_t> LinkRemainderExtractor(const Phrase& p) {
  std::uint64_t link = p.m_link;
  int exp = link ? (63 - __builtin_clzll(link)) : 0;
  std::uint64_t remainder = link - (1ULL << exp);
  int rem_bytes = (exp + 7) / 8;
  std::vector<std::uint8_t> bytes;
  bytes.reserve(rem_bytes);
  for (int i = 0; i < rem_bytes; ++i) {
    bytes.push_back(static_cast<std::uint8_t>((remainder >> (8 * i)) & 0xFF));
  }
  return bytes;
}

struct Measurement {
  std::size_t retained = 0;
  std::size_t peak = 0;
};

// Builds the full encoding (Elias-Fano lengths + Huffman shaped wavelet trees
// for the remaining fields) and reports the memory it consumes.  When
// split_link is true the link field is encoded as exponent + remainder instead
// of a raw 64-bit value.
Measurement Measure(const PhraseVector& phrases, std::uint64_t text_len,
                    bool split_link) {
  Measurement result;

  g_outstanding = 0;
  g_peak = 0;
  g_counting = true;

  {
    EliasFanoCoder lengths;
    lengths.build(const_cast<PhraseVector&>(phrases),
                  static_cast<int>(text_len));

    HuffmanShapedWaveletTree chars;
    chars.build(const_cast<PhraseVector&>(phrases), CharExtractor);

    HuffmanShapedWaveletTree links;
    HuffmanShapedWaveletTree exponents;
    HuffmanShapedWaveletTree remainders;
    if (split_link) {
      // Exponent and remainder are each stored in their own wavelet tree.
      exponents.build(const_cast<PhraseVector&>(phrases),
                      LinkExponentExtractor);
      remainders.build(const_cast<PhraseVector&>(phrases),
                       LinkRemainderExtractor);
    } else {
      links.build(const_cast<PhraseVector&>(phrases), LinkExtractor);
    }

    result.retained = g_outstanding;
    result.peak = g_peak;
  }

  g_counting = false;
  return result;
}

// Returns the total compressed size (sum of the compressed 8 KiB blocks).
std::size_t MeasureZstd(const std::vector<std::uint8_t>& text) {
  zstd_block::Result compressed = zstd_block::Compress(text);
  return compressed.total_compressed;
}

void RunCase(const char* label, const std::vector<std::uint8_t>& text) {
  PhraseVector phrases = BuildParsing(text);
  std::uint64_t text_len = static_cast<std::uint64_t>(text.size());

  Measurement raw = Measure(phrases, text_len, /*split_link=*/false);
  Measurement split = Measure(phrases, text_len, /*split_link=*/true);
  std::size_t zstd_bytes = MeasureZstd(text);

  std::size_t count = phrases.size();
  double raw_bytes_per_phrase =
      count ? static_cast<double>(raw.retained) / static_cast<double>(count) : 0.0;
  double split_bytes_per_phrase =
      count ? static_cast<double>(split.retained) / static_cast<double>(count) : 0.0;
  double raw_bits_per_byte =
      text_len
          ? (static_cast<double>(raw.retained) * 8.0) /
                static_cast<double>(text_len)
          : 0.0;
  double split_bits_per_byte =
      text_len
          ? (static_cast<double>(split.retained) * 8.0) /
                static_cast<double>(text_len)
          : 0.0;
  double zstd_bits_per_byte =
      text_len
          ? (static_cast<double>(zstd_bytes) * 8.0) /
                static_cast<double>(text_len)
          : 0.0;

  std::printf(
      "%-14s text_len=%-9llu phrases=%-8zu\n"
      "  raw-link   retained=%-10zu peak=%-10zu bytes/phrase=%.2f "
      "bits/input_byte=%.3f\n"
      "  split-link retained=%-10zu peak=%-10zu bytes/phrase=%.2f "
      "bits/input_byte=%.3f\n"
      "  zstd-8k    compressed=%-9zu blocks=%-6zu "
      "bits/input_byte=%.3f\n",
      label, static_cast<unsigned long long>(text_len), count, raw.retained,
      raw.peak, raw_bytes_per_phrase, raw_bits_per_byte, split.retained,
      split.peak, split_bytes_per_phrase, split_bits_per_byte, zstd_bytes,
      (text.size() + zstd_block::kDefaultBlockSize - 1) /
          zstd_block::kDefaultBlockSize,
      zstd_bits_per_byte);
  std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf(
      "Memory benchmark: full LZ-End phrase encoding\n"
      "  lengths -> Elias-Fano, other fields -> Huffman shaped wavelet tree\n"
      "  (phrases are produced by the LZ-End parser from real text)\n"
      "  each case is reported as: raw 64-bit link vs. exponent+remainder, "
      "plus zstd on 8 KiB blocks\n\n");

  std::size_t size = 16u << 20;  // 16 MiB of text per generated category
  if (argc > 1) {
    size = static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10));
  }

  RunCase("random", RandomText(size, 0xDEADBEEFULL));
  RunCase("repeating", RepeatingWordsText(size));

  std::vector<std::uint8_t> wiki;
  if (WikipediaText(size, wiki)) {
    RunCase("wikipedia", wiki);
  } else {
    std::printf("wikipedia     skipped (file not found)\n");
  }

  std::vector<std::uint8_t> code = CollectProjectSources();
  if (!code.empty()) {
    // Persist the combined text so it can be inspected as a single file.
    std::ofstream ofs("benchmarks/project_sources.txt", std::ios::binary);
    if (ofs) {
      ofs.write(reinterpret_cast<const char*>(code.data()),
                static_cast<std::streamsize>(code.size()));
    }
    RunCase("source-code", code);
  } else {
    std::printf("source-code   skipped (no sources found)\n");
  }

  return 0;
}