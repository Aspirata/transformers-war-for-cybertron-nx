#include "generated/default/wfc_init.h"
#include "graphics.h"

#include <array>
#include <atomic>
#include <fstream>
#include <span>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
#include <vector>

extern "C" {
#include <switch/crypto/sha256.h>
#include <libavutil/lzo.h>
}

#include <rex/filesystem.h>
#include <rex/input/input_system.h>
#include <rex/input/switch/switch_input_driver.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/rex_app.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xfile.h>

namespace {

// The asynchronous reader queues work on another thread. Keep only the file
// coordinates and a prefix for diagnostics, never a pointer into the reader.
std::filesystem::path cooked_root;
constexpr uint32_t kBlockBytes = 128 * 1024;
constexpr uint32_t kAsyncLzoReturn = 0x82B2EE44;

struct PackedRead {
  uint32_t input, output, size, offset;
  std::array<char, 128> package{};
  std::array<uint8_t, 16> prefix{};
};

// Two pending chunks are typical. Eviction just disables a retry. Replace a
// previous allocation at the same input address before publishing a new job.
std::mutex reads_mutex;
std::array<PackedRead, 64> reads{};
size_t next_read = 0;

void RecordRead(const PackedRead& read) {
  std::lock_guard lock(reads_mutex);
  for (auto& old : reads) {
    if (old.input == read.input) {
      old = read;
      return;
    }
  }
  reads[next_read++ % reads.size()] = read;
}

PackedRead FindRead(uint32_t input, uint32_t output, uint32_t size) {
  std::lock_guard lock(reads_mutex);
  for (const auto& read : reads) {
    if (read.input == input && read.output == output && read.size == size) return read;
  }
  return {};
}

// sub_829C2810 uses a 128 KiB read window. A complete sequential hit
// advances only the cursor. Leave refills and split reads to the guest.
bool CopyWindow(uint8_t* base, uint32_t window, uint32_t start, uint32_t cursor,
                uint32_t dest, uint32_t size) {
  if (!window || !dest || !size || size > kBlockBytes || cursor < start ||
      cursor - start > kBlockBytes - size || cursor > INT32_MAX - size ||
      uint64_t(window) + kBlockBytes > 0x80000000ull ||
      uint64_t(dest) + size > 0x80000000ull ||
      (dest < window + kBlockBytes && window < dest + size)) return false;
  std::memcpy(base + dest, base + window + (cursor - start), size);
  return true;
}

bool RecoverPackageBlock(const PackedRead& read, std::span<const uint8_t> failed,
                         std::span<uint8_t> output) {
  if (!read.package[0] || read.size != failed.size() || read.size < 256 ||
      read.size > 2 * kBlockBytes || output.size() < kBlockBytes + AV_LZO_OUTPUT_PADDING) return false;
  std::ifstream file(cooked_root / read.package.data(), std::ios::binary);
  if (!file.seekg(read.offset)) return false;
  std::unique_ptr<uint8_t[]> packed(new (std::nothrow) uint8_t[read.size + AV_LZO_INPUT_PADDING]{});
  if (!packed || !file.read(reinterpret_cast<char*>(packed.get()), read.size)) return false;

  // Preserve the digest check on the title mesh. Pin the run 087 block too.
  constexpr std::array<uint8_t, 32> shell = {
      0x96, 0x8b, 0x6f, 0x3f, 0x06, 0x9a, 0xae, 0x24, 0x9a, 0xef, 0x41, 0xa8, 0xd4, 0x20, 0x9c, 0x56,
      0x99, 0x90, 0x9b, 0x63, 0x85, 0x18, 0x53, 0xbd, 0x5a, 0xb0, 0x4b, 0xf7, 0xb8, 0x9f, 0x46, 0xbd};
  constexpr std::array<uint8_t, 32> base_map = {
      0xc8, 0x57, 0x26, 0x8e, 0x1d, 0x16, 0xde, 0x48, 0xc6, 0x10, 0x93, 0x65, 0x42, 0x7a, 0xbf, 0xf1,
      0x66, 0xb9, 0x52, 0x11, 0xa8, 0xae, 0x80, 0x37, 0x72, 0x04, 0x11, 0x37, 0xe5, 0x51, 0xcc, 0x82};
  const std::string_view name(read.package.data());
  const bool menu = name == "UI_FrontEnd_m.xxx" && read.offset == 0x46F9DF;
  const bool campaign = name == "A1_IAC_Base_m.xxx" && read.offset == 0x16EC6A;
  if (menu || campaign) {
    std::array<uint8_t, 32> digest{};
    sha256CalculateHash(digest.data(), packed.get(), read.size);
    if (digest != (menu ? shell : base_map)) return false;
  }

  unsigned matches = 0;
  for (size_t pos = 4096; pos + 128 <= failed.size(); pos += 8192) {
    matches += std::memcmp(failed.data() + pos, packed.get() + pos, 128) == 0;
  }
  const bool changed = std::memcmp(read.prefix.data(), failed.data(), read.prefix.size()) != 0;
  REXLOG_WARN("WFC: LZO retry {} at 0x{:X}, {} matching regions, prefix changed since read: {}",
              read.package.data(), read.offset, matches, changed);
  // A buffer overwritten after the read can lose every matching region.
  // Only accept that case with a pinned digest and the original read prefix.
  if (matches < 2 && !((menu || campaign) &&
      std::memcmp(read.prefix.data(), packed.get(), read.prefix.size()) == 0)) return false;
  int remaining = read.size;
  int space = kBlockBytes;
  const int result = av_lzo1x_decode(output.data(), &space, packed.get(), &remaining);
  return result == 0 && remaining == 0 && space == 0;
}

void TraceFirstCall(std::atomic_flag& seen, const char* entry, uint32_t caller) {
  if (!seen.test_and_set(std::memory_order_relaxed)) {
    REXLOG_INFO("WFC: first {} call from guest return address 0x{:08X}", entry, caller);
  }
}

class WfcSwitchApp final : public rex::ReXApp {
 public:
  explicit WfcSwitchApp(rex::ui::WindowedAppContext& context)
      : ReXApp(context, "wfc", PPCImageConfig) {}

  static std::unique_ptr<rex::ui::WindowedApp> Create(rex::ui::WindowedAppContext& context) {
    return std::make_unique<WfcSwitchApp>(context);
  }

 private:
  void OnConfigurePaths(rex::PathConfig& paths) override {
    const auto folder = rex::filesystem::GetExecutableFolder();
    if (paths.game_data_root.empty()) {
      paths.game_data_root = folder / "game";
    }
    cooked_root = paths.game_data_root / "TransGame" / "CookedXenon";
  }

  void OnPostInitLogging() override {
    REXLOG_INFO("WFC Switch build, local attempt {}", WFC_BUILD_ATTEMPT);
  }

  void OnPreSetup(rex::RuntimeConfig& config) override {
    config.gpu_plugin.clear();
    config.graphics = CreateSwitchGraphicsSystem();
    // The native pad driver polls libnx directly. The desktop mouse and
    // keyboard driver can keep a stale window reference during SDK shutdown.
    config.input_factory = [](bool) -> std::unique_ptr<rex::system::IInputSystem> {
      auto input = std::make_unique<rex::input::InputSystem>(nullptr);
      auto pad = std::make_unique<rex::input::nx::SwitchInputDriver>(nullptr, 0);
      if (XSUCCEEDED(pad->Setup())) {
        input->AddDriver(std::move(pad));
      }
      input->SetDeviceAssignment(std::make_unique<rex::input::SlotAssignment>());
      return input;
    };
  }

  bool ConstructRuntime(const rex::PathConfig& paths) override {
    std::error_code error;
    if (!std::filesystem::is_regular_file(paths.game_data_root / "TransGame" / "Xbox360TOC.txt",
                                          error)) {
      REXLOG_ERROR("WFC: missing TransGame/Xbox360TOC.txt under {}", paths.game_data_root.string());
      return false;
    }
    if (!ReXApp::ConstructRuntime(paths)) {
      return false;
    }
    REXLOG_INFO("WFC: loaded default.xex from {}", paths.game_data_root.string());
    return true;
  }

  void OnPostLaunchModule(rex::system::XThread*) override {
    REXLOG_INFO("WFC: resuming initial guest thread");
  }
};

}  // namespace

// Entry points verified for the retail XEX with SHA-256 107314b11111cef557b9bcee243b0a865c964f59cde99030c152265033934b22.
// The strong definitions trace the generated functions and forward all guest state unchanged.
REX_EXTERN(xstart) {
  REXLOG_INFO("WFC: entered recompiled Xbox 360 code at 0x826FB0B8");
  __imp__xstart(ctx, base);
}

#ifdef WFC_AUDIO_WAKE
namespace {
struct AudioWait {
  size_t handles;
  uint32_t calls = 0;
  uint32_t wakes = 0;
};
thread_local AudioWait* active_audio_wait = nullptr;

struct AudioWaitScope {
  AudioWait* previous = active_audio_wait;
  explicit AudioWaitScope(AudioWait& current) { active_audio_wait = &current; }
  ~AudioWaitScope() { active_audio_wait = previous; }
};

void ReportAudioWait(AudioWait& wait) {
  if (++wait.calls == 1920) {
    REXLOG_INFO("WFC audio wait: {} handles, {} early wakes in 1920 calls", wait.handles, wait.wakes);
    wait.calls = wait.wakes = 0;
  }
}
}  // namespace

extern "C" uint32_t* WfcAudioWakeCounter(size_t count) {
  return active_audio_wait && active_audio_wait->handles == count ? &active_audio_wait->wakes : nullptr;
}

// 0x8311B92C returns from the mixer's stop, reconfigure, data wait.
REX_EXTERN(sub_8311B8A0) {
  static thread_local AudioWait mixer{3};
  AudioWaitScope scope(mixer);
  __imp__sub_8311B8A0(ctx, base);
  ReportAudioWait(mixer);
}

// 0x8311EEC8 returns from the render callback's stop, buffer ready wait.
REX_EXTERN(sub_8311EE48) {
  static thread_local AudioWait render{2};
  AudioWaitScope scope(render);
  __imp__sub_8311EE48(ctx, base);
  ReportAudioWait(render);
}
#endif

REX_EXTERN(sub_82480360) {
  static std::atomic_flag seen;
  TraceFirstCall(seen, "Direct3D device creation at 0x82480360", static_cast<uint32_t>(ctx.lr));
  __imp__sub_82480360(ctx, base);
}

REX_EXTERN(sub_8248E850) {
  static std::atomic_flag seen;
  TraceFirstCall(seen, "Direct3D swap at 0x8248E850", static_cast<uint32_t>(ctx.lr));
  __imp__sub_8248E850(ctx, base);
}

REX_EXTERN(sub_82486FB8) {
  // Read the original physical copy before registration can patch it.
  RegisterSwitchVertexShader(ctx.r3.u32, ctx.r4.u32);
  __imp__sub_82486FB8(ctx, base);
}

REX_EXTERN(sub_829C2810) {
  // At this call site r7 receives the packed data, and r16 is the
  // destination the producer will put in the same 28-byte worker record.
  if (ctx.lr != 0x82B2EAC4 || ctx.r5.u32 != UINT32_MAX) {
    __imp__sub_829C2810(ctx, base);
    return;
  }
  const auto reader = ctx.r3.u32;
  const auto handle = uint32_t(ctx.r4.u64 >> 32);
  const auto word = [&](uint32_t offset) {
    return rex::memory::load_and_swap<uint32_t>(base + reader + offset);
  };
  PackedRead read{ctx.r7.u32, ctx.r16.u32, ctx.r6.u32, word(200)};
  if (word(188) == handle &&
      CopyWindow(base, word(196), word(192), read.offset, read.input, read.size)) {
    rex::memory::store_and_swap<uint32_t>(base + reader + 200, read.offset + read.size);
    ctx.r3.s64 = 1;
    static std::atomic_flag seen;
    TraceFirstCall(seen, "native compressed package window copy", uint32_t(ctx.lr));
  } else {
    __imp__sub_829C2810(ctx, base);
  }

  if (ctx.r3.u32 == 1 && read.input && read.size >= read.prefix.size() &&
      read.size <= 2 * kBlockBytes && word(200) == uint64_t(read.offset) + read.size) {
    auto file = REX_KERNEL_OBJECTS()->LookupObject<rex::system::XFile>(handle);
    if (file) {
      const std::string_view name = file->name();
      if (name.ends_with(".xxx") && name.size() < read.package.size() &&
          name.find_first_of("/\\:") == std::string_view::npos) {
        std::memcpy(read.package.data(), name.data(), name.size());
        std::memcpy(read.prefix.data(), base + read.input, read.prefix.size());
      }
    }
  }
  RecordRead(read);
}

REX_EXTERN(sub_82B1CC80) {
  // The package reader uses this virtual call to load the index consumed by
  // sub_82B89DD8 at 0x82B89E2C. Report an implausible value without changing it.
  const bool read_package_index = ctx.lr == 0x82B89E18 && ctx.r5.u32 == 4;
  const uint32_t archive = ctx.r3.u32;
  const uint32_t output = ctx.r4.u32;
  __imp__sub_82B1CC80(ctx, base);
  if (read_package_index) {
    const auto index = rex::memory::load_and_swap<uint32_t>(base + output);
    static std::atomic_flag reported;
    if (index >= (1u << 24) && !reported.test_and_set(std::memory_order_relaxed)) {
      const auto position = rex::memory::load_and_swap<uint32_t>(base + archive + 156);
      const auto table = rex::memory::load_and_swap<uint32_t>(base + uint32_t(ctx.r30.u32 - 68));
      REXLOG_ERROR("WFC: package index 0x{:08X} from archive 0x{:08X} at position 0x{:08X}, table 0x{:08X}",
                   index, archive, position, table);
    }
  }
}

// LZO1X decoder for the verified XEX. The four direct arguments are the input
// pointer, input length, output pointer and big-endian output capacity/result.
REX_EXTERN(sub_835846E0) {
  const uint32_t input_address = ctx.r3.u32;
  const uint32_t input_size = ctx.r4.u32;
  const uint32_t output_address = ctx.r5.u32;
  const uint32_t size_address = ctx.r6.u32;
  const auto valid_range = [](uint32_t address, uint32_t size) {
    return address != 0 && uint64_t(address) + size <= (uint64_t{1} << 32);
  };
  if (!valid_range(size_address, sizeof(uint32_t))) {
    ctx.r3.s64 = -1;
    return;
  }
  const auto capacity = rex::memory::load_and_swap<uint32_t>(base + size_address);
  rex::memory::store_and_swap<uint32_t>(base + size_address, 0);
  constexpr auto max_size = uint32_t(std::numeric_limits<int>::max());
  if (input_size < 3 || input_size > max_size || !valid_range(input_address, input_size)) {
    ctx.r3.s64 = -4;  // LZO_E_INPUT_OVERRUN
    return;
  }
  if (!capacity || capacity > max_size || !valid_range(output_address, capacity)) {
    ctx.r3.s64 = -5;  // LZO_E_OUTPUT_OVERRUN
    return;
  }

  // FFmpeg requires padding. Keep it on the host so the decoder never reads
  // or writes across the end of a guest streaming buffer for that padding.
  struct DecodeBuffers {
    std::vector<uint8_t> input;
    std::vector<uint8_t> output;
  };
  static thread_local DecodeBuffers scratch;
  try {
    scratch.input.resize(size_t(input_size) + AV_LZO_INPUT_PADDING);
    scratch.output.resize(size_t(capacity) + AV_LZO_OUTPUT_PADDING);
  } catch (const std::bad_alloc&) {
    ctx.r3.s64 = -2;  // LZO_E_OUT_OF_MEMORY
    return;
  }
  std::memcpy(scratch.input.data(), base + input_address, input_size);
  std::fill_n(scratch.input.data() + input_size, AV_LZO_INPUT_PADDING, uint8_t{0});
  int input_remaining = static_cast<int>(input_size);
  int output_remaining = static_cast<int>(capacity);
  const int error =
      av_lzo1x_decode(scratch.output.data(), &output_remaining, scratch.input.data(), &input_remaining);
  if ((error || input_remaining) && ctx.lr == kAsyncLzoReturn &&
      capacity == kBlockBytes &&
      RecoverPackageBlock(FindRead(input_address, output_address, input_size),
                          {scratch.input.data(), input_size}, scratch.output)) {
    std::memcpy(base + output_address, scratch.output.data(), capacity);
    rex::memory::store_and_swap<uint32_t>(base + size_address, capacity);
    REXLOG_INFO("WFC: restored {} packed bytes after LZO error {} for output 0x{:08X}",
                input_size, error, output_address);
    ctx.r3.s64 = 0;
    return;
  }
  if (error || input_remaining) {
    static std::atomic<uint32_t> reported{0};
    if (reported.fetch_add(1, std::memory_order_relaxed) < 4) {
      REXLOG_ERROR("WFC: LZO error {}, input 0x{:08X}/{} ({} bytes left), output 0x{:08X}/{} "
                   "({} bytes left), guest caller 0x{:08X}",
                   error, input_address, input_size, input_remaining, output_address, capacity,
                   output_remaining, uint32_t(ctx.lr));
    }
    ctx.r3.s64 = -1;  // LZO_E_ERROR
    if (error & AV_LZO_INPUT_DEPLETED) {
      ctx.r3.s64 = -4;
    } else if (error & AV_LZO_OUTPUT_FULL) {
      ctx.r3.s64 = -5;
    } else if (error & AV_LZO_INVALID_BACKPTR) {
      ctx.r3.s64 = -6;
    } else if (!error) {
      ctx.r3.s64 = -8;  // LZO_E_INPUT_NOT_CONSUMED
    }
    return;
  }
  const auto written = capacity - uint32_t(output_remaining);
  std::memcpy(base + output_address, scratch.output.data(), written);
  rex::memory::store_and_swap<uint32_t>(base + size_address, written);
  ctx.r3.s64 = 0;
}

REX_DEFINE_APP(wfc, WfcSwitchApp::Create)
