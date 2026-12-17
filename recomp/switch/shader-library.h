#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <vector>

#include <rex/x360/shader_entry.h>
#include <xxhash.h>

namespace wfc {

// An index of WFCS records. Loading on first use keeps the disc library's
// SPIR-V off the Switch heap until a draw actually needs it.
class ShaderLibrary {
 public:
  enum class Kind { Capture, Disc };

  bool Open(const std::filesystem::path& path, Kind kind) {
    records_.clear();
    vertex_shapes_.clear();
    shaders_.clear();
    aliases_.clear();
    registrations_.clear();
    file_ = std::ifstream(path, std::ios::binary | std::ios::ate);
    const auto length = file_.tellg();
    if (length < std::streamoff(kSignature.size()) ||
        (kind == Kind::Capture && length > std::streamoff(32u << 20))) {
      return false;
    }
    const auto size = static_cast<uint64_t>(length);
    file_.seekg(0);
    std::array<char, kSignature.size()> signature{};
    if (!Read(std::span(signature)) || signature != kSignature) {
      return false;
    }
    std::map<Key, Record> records;
    std::multimap<uint64_t, Key> shapes;
    for (uint64_t cursor = signature.size(); cursor < size;) {
      constexpr size_t header_bytes = 7 * sizeof(uint32_t) + sizeof(uint64_t);
      if (size - cursor < header_bytes) {
        return false;
      }
      std::array<uint32_t, 7> metadata{};
      std::array<uint64_t, 1> hash{};
      if (!Read(std::span(metadata)) || !Read(std::span(hash))) {
        return false;
      }
      const auto [pixel, xenos_words, spirv_words, elements, samplers, outputs, kills] = metadata;
      cursor += header_bytes;
      const auto words = uint64_t(xenos_words) + spirv_words + elements + samplers;
      const uint32_t max_elements = kind == Kind::Disc ? 32 : 16;
      if (pixel > 1 || !xenos_words || xenos_words > 0xFFFF || xenos_words % 3 ||
          spirv_words < 5 || words > (size - cursor) / 4 || elements > max_elements ||
          samplers > 16 || outputs > 31 || (pixel && elements)) {
        return false;
      }
      const Key key{pixel != 0, hash[0]};
      const Record record{cursor, xenos_words, spirv_words, elements, samplers, outputs, kills};
      if (!records.emplace(key, record).second) {
        return false;
      }
      if (kind == Kind::Disc && !pixel) {
        std::vector<uint32_t> code(xenos_words);
        if (!Seek(cursor + (elements + samplers) * 4) || !Read(std::span(code)) ||
            Fingerprint(code) != key.second) {
          return false;
        }
        if (const auto shape = VertexShape(code); !shape.empty()) {
          shapes.emplace(Fingerprint(shape), key);
        }
      }
      cursor += words * 4;
      if (!Seek(cursor)) {
        return false;
      }
    }
    records_ = std::move(records);
    vertex_shapes_ = std::move(shapes);
    return true;
  }

  size_t size() const { return records_.size(); }
  size_t loaded() const { return shaders_.size(); }

  const rex::x360::EntradaShader* Find(bool pixel, std::span<const uint32_t> code) {
    return Find(pixel, Fingerprint(code), code);
  }

  const rex::x360::EntradaShader* Find(bool pixel, uint64_t hash, std::span<const uint32_t> code,
                                      uint64_t registered_hash = 0) {
    const Key key{pixel, hash};
    if (const auto exact = records_.find(key); exact != records_.end()) {
      return Load(exact);
    }
    if (pixel || vertex_shapes_.empty()) {
      return nullptr;
    }
    if (registered_hash) {
      const auto original = records_.find({false, registered_hash});
      if (original != records_.end()) {
        const auto key_pair = std::pair{registered_hash, hash};
        if (const auto cached = registrations_.find(key_pair); cached != registrations_.end()) {
          if (cached->second) {
            return cached->second;
          }
        } else {
          const auto* entry = Load(original);
          const auto* match = entry && Compatible(*entry, code) ? entry : nullptr;
          registrations_.emplace(key_pair, match);
          if (match) {
            return match;
          }
        }
      }
    }
    if (const auto cached = aliases_.find(hash); cached != aliases_.end()) {
      return cached->second;
    }
    const auto shape = VertexShape(code);
    const rex::x360::EntradaShader* candidate = nullptr;
    if (!shape.empty()) {
      const auto [begin, end] = vertex_shapes_.equal_range(Fingerprint(shape));
      for (auto it = begin; it != end; ++it) {
        const auto* entry = Load(records_.find(it->second));
        if (!entry) {
          continue;
        }
        if (Compatible(*entry, code)) {
          // Several containers can share a body but name different inputs.
          // An ambiguous fetch layout needs a title registration trace.
          if (candidate) {
            candidate = nullptr;
            break;
          }
          candidate = entry;
        }
      }
    }
    aliases_.emplace(hash, candidate);
    return candidate;
  }

 private:
  static_assert(std::endian::native == std::endian::little);
  static constexpr std::array<char, 8> kSignature{'W', 'F', 'C', 'S', 1, 0, 0, 0};
  using Key = std::pair<bool, uint64_t>;

  struct Record {
    uint64_t position;
    uint32_t xenos_words, spirv_words, elements, samplers, outputs, kills;
  };

  struct Shader {
    rex::x360::EntradaShader entry;
    std::vector<uint32_t> spirv;
  };

  static uint64_t Fingerprint(std::span<const uint32_t> code) {
    return XXH3_64bits(code.data(), code.size_bytes());
  }

  static std::vector<uint32_t> VertexShape(std::span<const uint32_t> code,
                                            std::vector<size_t>* fetches = nullptr) {
    if (code.empty() || code.size() % 3) {
      return {};
    }
    const size_t slots = code.size() / 3;
    size_t control_end = slots;
    // Vertex and texture fetch instructions share instruction slots with ALU.
    // Only EXEC clause sequencing bits can identify their type.
    std::vector<uint8_t> instructions(slots);
    for (size_t i = 0; i < control_end; ++i) {
      const auto a = std::byteswap(code[3 * i]);
      const auto b = std::byteswap(code[3 * i + 1]);
      const auto c = std::byteswap(code[3 * i + 2]);
      const std::array clauses{a, (b >> 16) | (c << 16)};
      const std::array opcodes{(b >> 12) & 15u, c >> 28};
      for (size_t half = 0; half < clauses.size(); ++half) {
        const uint32_t op = opcodes[half];
        if (!((op >= 1 && op <= 6) || op == 13 || op == 14)) {
          continue;
        }
        const uint32_t clause = clauses[half];
        const size_t start = clause & 0xFFF;
        const size_t count = (clause >> 12) & 7;
        if (start <= i || count > 6 || start + count > slots) {
          return {};
        }
        control_end = std::min(control_end, start);
        for (size_t j = 0; j < count; ++j) {
          const uint8_t kind = 1 + ((clause >> (16 + j * 2)) & 1);
          if (instructions[start + j] && instructions[start + j] != kind) {
            return {};
          }
          instructions[start + j] = kind;
        }
      }
    }
    std::vector<uint32_t> shape(code.begin(), code.end());
    bool has_fetch = false;
    for (size_t i = 0; i < slots; ++i) {
      if (!instructions[i]) {
        continue;
      }
      if (i < control_end) {
        return {};
      }
      const uint32_t w0 = std::byteswap(code[3 * i]);
      if (instructions[i] != 2 || (w0 & 31) != 0) {
        continue;
      }
      has_fetch = true;
      // Keep register operands, ALU and control flow. Check effective index
      // and swizzle compatibility before accepting a live fetch layout.
      shape[3 * i] &= std::byteswap(0xC00FFFFFu);
      shape[3 * i + 1] &= std::byteswap(0xBF000000u);
      shape[3 * i + 2] &= std::byteswap(0x80000000u);
      if (fetches) {
        fetches->push_back(3 * i);
      }
    }
    return has_fetch ? shape : std::vector<uint32_t>{};
  }

  static bool CanRemap(uint32_t original, uint32_t live) {
    std::array<uint32_t, 4> channels{7, 7, 7, 7};
    for (uint32_t shift = 0; shift < 12; shift += 3) {
      const uint32_t source = (original >> shift) & 7;
      const uint32_t target = (live >> shift) & 7;
      if (source >= 4) {
        if (source != target) return false;
      } else {
        if (target >= 6 || (channels[source] != 7 && channels[source] != target)) return false;
        channels[source] = target;
      }
    }
    return true;
  }

  static bool Compatible(const rex::x360::EntradaShader& entry, std::span<const uint32_t> live) {
    if (entry.microcodigo.size() != live.size()) {
      return false;
    }
    std::vector<uint32_t> original(live.size());
    std::transform(entry.microcodigo.begin(), entry.microcodigo.end(), original.begin(),
                   [](uint32_t word) { return std::byteswap(word); });
    std::vector<size_t> fetches;
    const auto shape = VertexShape(original, &fetches);
    if (shape.empty() || VertexShape(live) != shape) {
      return false;
    }
    constexpr uint32_t mini = 1u << 30;
    constexpr uint32_t index_operand = 0xC0000FE0;
    constexpr uint32_t round_index = 1u << 15;
    size_t original_full = SIZE_MAX;
    size_t live_full = SIZE_MAX;
    for (const size_t instr : fetches) {
      const auto original_layout = entry.microcodigo[instr + 1];
      const auto live_layout = std::byteswap(live[instr + 1]);
      if (!(original_layout & mini)) original_full = instr;
      if (!(live_layout & mini)) live_full = instr;
      if (original_full == SIZE_MAX || live_full == SIZE_MAX ||
          ((original[original_full] ^ live[live_full]) & std::byteswap(index_operand)) ||
          ((original[original_full + 1] ^ live[live_full + 1]) & std::byteswap(round_index)) ||
          !CanRemap(original_layout, live_layout)) {
        return false;
      }
    }
    return true;
  }

  bool Seek(uint64_t position) {
    file_.clear();
    return bool(file_.seekg(static_cast<std::streamoff>(position)));
  }

  template <class T, size_t Extent>
  bool Read(std::span<T, Extent> output) {
    return bool(file_.read(reinterpret_cast<char*>(output.data()),
                           static_cast<std::streamsize>(output.size_bytes())));
  }

  const rex::x360::EntradaShader* Load(std::map<Key, Record>::const_iterator found) {
    const auto& [key, record] = *found;
    if (const auto loaded = shaders_.find(key); loaded != shaders_.end()) {
      return loaded->second.spirv.empty() ? nullptr : &loaded->second.entry;
    }
    // Keep failures marked and live entries at stable addresses for the
    // renderer's vertex layouts and compiled shaders, which retain pointers.
    auto& shader = shaders_[key];
    if (!Seek(record.position)) {
      return nullptr;
    }
    auto& entry = shader.entry;
    entry.vertices = !key.first;
    entry.numero = static_cast<uint32_t>(shaders_.size());
    entry.huella = key.second;
    entry.salidas = record.outputs;
    entry.kills = record.kills;
    entry.descarta = record.kills > 1;
    for (uint32_t i = 0; i < record.elements; ++i) {
      std::array<uint32_t, 1> element{};
      if (!Read(std::span(element)) || (element[0] & 0xFFFF) >= record.xenos_words / 3) {
        return nullptr;
      }
      entry.elementos.push_back({uint16_t(element[0]), uint8_t(element[0] >> 16), uint8_t(element[0] >> 24)});
    }
    for (uint32_t i = 0; i < record.samplers; ++i) {
      std::array<uint16_t, 2> sampler{};
      if (!Read(std::span(sampler)) || sampler[0] >= 16 || sampler[1] < 12 || sampler[1] > 14) {
        return nullptr;
      }
      entry.samplers.push_back({sampler[0], sampler[1], false});
    }
    entry.microcodigo.resize(record.xenos_words);
    std::vector<uint32_t> spirv(record.spirv_words);
    if (!Read(std::span(entry.microcodigo)) || Fingerprint(entry.microcodigo) != key.second ||
        !Read(std::span(spirv)) || spirv[0] != 0x07230203) {
      return nullptr;
    }
    for (auto& word : entry.microcodigo) {
      word = std::byteswap(word);
    }
    shader.spirv = std::move(spirv);
    entry.spirv = shader.spirv;
    return &entry;
  }

  std::ifstream file_;
  std::map<Key, Record> records_;
  std::multimap<uint64_t, Key> vertex_shapes_;
  std::map<Key, Shader> shaders_;
  std::map<uint64_t, const rex::x360::EntradaShader*> aliases_;
  std::map<std::pair<uint64_t, uint64_t>, const rex::x360::EntradaShader*> registrations_;
};

}  // namespace wfc
