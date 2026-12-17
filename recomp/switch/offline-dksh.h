#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <tuple>
#include <vector>

namespace wfc {

// The PC precompiler writes WFDK. Keep the immutable index in memory and
// read just the DKSH payload for a shader variant on its first draw.
class OfflineDksh {
 public:
  explicit OfflineDksh(const std::filesystem::path& path)
      : file_(path, std::ios::binary | std::ios::ate) {
    static_assert(std::endian::native == std::endian::little);
    constexpr size_t header_size = 16;
    constexpr size_t record_size = 32;
    const auto length = file_.tellg();
    if (length < std::streamoff(header_size)) {
      return;
    }
    const auto file_size = static_cast<uint64_t>(length);
    file_.seekg(0);
    std::array<uint32_t, 4> header{};
    if (!Take(header) || header[0] != 0x4B444657 || header[1] != 1 || header[3] != record_size ||
        header[2] > (file_size - header_size) / record_size) {
      return;
    }
    const uint64_t data_start = header_size + uint64_t(header[2]) * record_size;
    std::vector<Entry> index;
    index.reserve(header[2]);
    for (uint32_t i = 0; i < header[2]; ++i) {
      uint64_t hash = 0;
      uint64_t offset = 0;
      std::array<uint32_t, 2> variant{};
      std::array<uint32_t, 2> payload{};
      if (!Take(hash) || !Take(variant) || !Take(offset) || !Take(payload) ||
          offset < data_start || offset > file_size ||
          payload[0] < 32 || payload[0] > file_size - offset) {
        return;
      }
      const Key key{hash, variant[0], variant[1]};
      if (!index.empty() && index.back().key >= key) {
        return;
      }
      index.push_back({key, offset, payload[0], payload[1]});
    }
    index_ = std::move(index);
  }

  size_t size() const { return index_.size(); }

  std::vector<uint8_t> Read(uint64_t hash, uint32_t specialization, uint32_t variant) {
    const Key key{hash, specialization, variant};
    const auto it = std::ranges::lower_bound(index_, key, {}, &Entry::key);
    if (it == index_.end() || it->key != key) {
      return {};
    }
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(it->offset));
    std::vector<uint8_t> data(it->size);
    if (!file_.read(reinterpret_cast<char*>(data.data()), data.size()) ||
        data[0] != 'D' || data[1] != 'K' || data[2] != 'S' || data[3] != 'H' ||
        Crc32(data) != it->checksum) {
      return {};
    }
    return data;
  }

  static uint32_t Crc32(std::span<const uint8_t> data) {
    static constexpr auto table = [] {
      std::array<uint32_t, 256> result{};
      for (uint32_t i = 0; i < result.size(); ++i) {
        uint32_t crc = i;
        for (int j = 0; j < 8; ++j) {
          crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320u : 0);
        }
        result[i] = crc;
      }
      return result;
    }();
    uint32_t crc = ~0u;
    for (const auto byte : data) {
      crc = table[(crc ^ byte) & 255] ^ (crc >> 8);
    }
    return ~crc;
  }

 private:
  using Key = std::tuple<uint64_t, uint32_t, uint32_t>;
  struct Entry {
    Key key;
    uint64_t offset;
    uint32_t size, checksum;
  };

  template <class T>
  bool Take(T& value) {
    return bool(file_.read(reinterpret_cast<char*>(&value), sizeof(value)));
  }

  std::ifstream file_;
  std::vector<Entry> index_;
};

}  // namespace wfc
