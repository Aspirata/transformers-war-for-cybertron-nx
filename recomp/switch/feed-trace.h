#pragma once

#include <cstdint>
#ifdef WFC_RENDER_TRACE
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#endif

namespace wfc::feed {
// Fixed-size records in the WFCFEED1 wire format, stored little-endian on Horizon.
// Kind 10 was used by build-86a for pre-HDR submissions.
enum Kind : uint64_t { Publish = 1, Take, Done, Submit, Flushed, Gpu, Clock, Frame, Early, HdrLead = 11 };
#ifndef WFC_RENDER_TRACE
inline constexpr uint64_t closing_work = 0;
inline void Mark(Kind, uint64_t, uint64_t = 0, uint64_t = 0) {}
#else
struct Event {
  uint64_t kind, cpu_ns, a, b, c;
};
static_assert(sizeof(Event) == 40);
inline std::array<Event, 16384> events;
inline std::atomic<bool> active{false};
inline std::mutex guard;
inline size_t count;
inline uint64_t dropped;
inline thread_local uint64_t closing_work;

inline uint64_t Now() {
  using namespace std::chrono;
  return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

inline void Mark(Kind kind, uint64_t a, uint64_t b = 0, uint64_t c = 0) {
  if (!active.load(std::memory_order_relaxed)) return;
  std::lock_guard lock(guard);
  if (!active.load(std::memory_order_relaxed)) return;
  if (count == events.size()) {
    ++dropped;
    return;
  }
  events[count++] = {kind, Now(), a, b, c};
}

// The graphics worker owns the capture boundaries and writes only between windows.
inline void Begin() {
  std::lock_guard lock(guard);
  count = 0;
  dropped = 0;
  active.store(true, std::memory_order_relaxed);
}

inline bool Save(const std::filesystem::path& path, uint64_t frame) {
  {
    std::lock_guard lock(guard);
    active.store(false, std::memory_order_relaxed);
  }
  std::ofstream out(path, std::ios::binary | std::ios::app);
  const uint64_t header[] = {frame, count, dropped};
  out.write("WFCFEED1", 8);
  out.write(reinterpret_cast<const char*>(header), sizeof(header));
  out.write(reinterpret_cast<const char*>(events.data()), count * sizeof(Event));
  out.close();
  return bool(out);
}
#endif
}  // namespace wfc::feed
