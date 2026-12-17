#include "graphics.h"
#include "deko-color.h"
#include "shader-library.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <rex/filesystem.h>
#include <rex/graphics/command_processor.h>
#include <rex/graphics/graphics_system.h>
#include <rex/graphics/flags.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/memory/ring_buffer.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/types.h>
#include <rex/ui/deko3d/presentador.h>
#include <rex/x360/decodificador.h>
#include <rex/x360/deko/destinos.h>
#include <rex/x360/deko/render.h>
#include <rex/x360/peticion.h>
#include <rex/x360/shader_entry.h>
#include <xxhash.h>

namespace {

namespace gpu = rex::graphics;

using ShaderKey = std::pair<bool, uint64_t>;

std::mutex registered_vertices_mutex;
std::map<uint32_t, uint64_t> registered_vertices;

uint64_t RegisteredVertex(uint32_t address) {
  const std::lock_guard lock(registered_vertices_mutex);
  const auto it = registered_vertices.find(address & 0x1FFFFFFF);
  return it == registered_vertices.end() ? 0 : it->second;
}

bool ReadableGuestRange(rex::memory::Memory& memory, uint32_t address, uint32_t size) {
  const uint64_t end = uint64_t(address) + size;
  if (!address || !size || end > (1ull << 32)) {
    return false;
  }
  for (uint64_t page = address; page < end; page = (page + 0x1000) & ~0xFFFull) {
    const uint32_t guest = static_cast<uint32_t>(page);
    auto* heap = memory.LookupHeap(guest);
    uint32_t protection = 0;
    if (!heap || !heap->QueryProtect(guest, &protection) || !(protection & rex::memory::kMemoryProtectRead)) {
      return false;
    }
  }
  return true;
}

class SwitchCommandProcessor final : public gpu::CommandProcessor {
 public:
  explicit SwitchCommandProcessor(gpu::GraphicsSystem* system)
      : CommandProcessor(system, system->kernel_state()) {}

 private:
  bool SetupContext() override {
    auto* provider = static_cast<rex::deko3d::ProveedorDeko3d*>(graphics_system_->provider());
    renderer_ = rex::x360::CrearDestinosDeko3d(provider, memory_);
    if (!renderer_) {
      REXLOG_ERROR("WFC: deko3d command processor initialization failed");
      return false;
    }

    const auto folder = rex::filesystem::GetExecutableFolder();
    if (!capture_shaders_.Open(folder / "wfc-shaders.bin", wfc::ShaderLibrary::Kind::Capture)) {
      REXLOG_WARN("WFC: capture shader pack is missing or invalid");
    }
    if (!disc_shaders_.Open(folder / "wfc-shaders-disc.bin", wfc::ShaderLibrary::Kind::Disc)) {
      REXLOG_WARN("WFC: disc shader library is missing or invalid");
    }
    REXLOG_INFO("WFC: indexed {} capture shaders and {} disc shaders",
                capture_shaders_.size(), disc_shaders_.size());
    const auto path = folder / "logs" /
                      ("wfc-shaders-" + std::to_string(WFC_BUILD_ATTEMPT) + ".xsh");
    shader_capture_.open(path, std::ios::binary | std::ios::trunc);
    if (shader_capture_) {
      // ReXGlue XESH v0x20201219. Record hashes and lengths use host byte order.
      constexpr std::array<unsigned char, 8> header{'X', 'E', 'S', 'H', 0x20, 0x20, 0x12, 0x19};
      shader_capture_.write(reinterpret_cast<const char*>(header.data()), header.size());
    } else {
      REXLOG_WARN("WFC: could not open shader capture at {}", path.string());
    }
    REXLOG_INFO("WFC: deko3d command processor ready");
    return true;
  }

  void ShutdownContext() override {
    shader_capture_.close();
    renderer_.reset();
  }

  void OnGammaRamp256EntryTableValueWritten() override { display_gamma_dirty_ = true; }

  void UpdateDisplayGamma(gpu::xenos::TextureFormat format) {
    const bool uses_pwl = format == gpu::xenos::TextureFormat::k_2_10_10_10 ||
                          format == gpu::xenos::TextureFormat::k_2_10_10_10_AS_16_16_16_16;
    if (uses_pwl ? !display_gamma_active_ : !display_gamma_dirty_) {
      return;
    }
    std::array<std::array<uint16_t, 3>, 256> ramp;
    const auto* table = gamma_ramp_256_entry_table();
    int max_delta = 0;
    for (uint32_t i = 0; i < ramp.size(); ++i) {
      const uint16_t linear = uint16_t((i * 1023 + 127) / 255);
      const auto& entry = table[i];
      if (uses_pwl) {
        // The current deko output shader has only the 256-entry lookup.
        ramp[i] = {linear, linear, linear};
      } else {
        ramp[i] = {entry.color_10_red, entry.color_10_green, entry.color_10_blue};
        for (const uint16_t channel : ramp[i]) {
          max_delta = std::max(max_delta, std::abs(int(channel) - linear));
        }
      }
    }
    renderer_->RampaGamma(ramp);
    display_gamma_active_ = !uses_pwl;
    display_gamma_dirty_ = uses_pwl;
    if (!uses_pwl) {
      const auto& mid = ramp[128];
      REXLOG_INFO("WFC: applied 256-entry display gamma at swap {}, format {}, "
                  "midpoint RGB {}/{}/{}, max delta from linear {} (10-bit)",
                  frames_, uint32_t(format), mid[0], mid[1], mid[2], max_delta);
    }
  }

  void IssueSwap(uint32_t frontbuffer_ptr, uint32_t width, uint32_t height) override {
    if (!renderer_ || !width || !height) {
      return;
    }
    const auto texture = rex::x360::LeerTexturaSwap(register_file_->values);
    const auto format = gpu::xenos::TextureFormat(texture.dword[1] & 0x3F);
    UpdateDisplayGamma(format);
    const auto presented = renderer_->Presentar(graphics_system_->presenter(), texture, width, height);
    if (!first_swap_) {
      first_swap_ = true;
      REXLOG_INFO("WFC: first GPU swap, front buffer 0x{:08X}, {}x{}, presented={}",
                  frontbuffer_ptr, width, height, presented);
    }
    if (presented && !first_present_) {
      first_present_ = true;
      REXLOG_INFO("WFC: deko3d presented a guest front buffer");
    }
    ++frames_;
    if (presented) {
      RecordFrameTime();
    }
    if (frames_ % 120 == 0) {
      auto& render = static_cast<rex::x360::RenderDk&>(*renderer_);
      render.WfcPollOcclusion(false);
      const auto results = render.WfcOcclusionResults();
      const auto measured = results[0] - occlusion_reported_[0];
      const auto hidden = results[1] - occlusion_reported_[1];
      if (occlusion_events_ || measured) {
        REXLOG_INFO("WFC: ZPD through swap {}: {} events, {} measured, {} hidden, {} fallback, last {} samples, "
                    "{} CPU cache ranges",
                    frames_, occlusion_events_, measured, hidden, occlusion_fallbacks_, results[2],
                    results[3] - occlusion_reported_[3]);
      }
      occlusion_reported_ = results;
      occlusion_events_ = occlusion_fallbacks_ = 0;
      if (missing_shader_draws_) {
        REXLOG_INFO("WFC: {} draws skipped for untranslated shaders in the last 120 frames", missing_shader_draws_);
        missing_shader_draws_ = 0;
      }
      if (reported_capture_loads_ != capture_shaders_.loaded() || reported_disc_loads_ != disc_shaders_.loaded()) {
        reported_capture_loads_ = capture_shaders_.loaded();
        reported_disc_loads_ = disc_shaders_.loaded();
        REXLOG_INFO("WFC: shader payloads read: {} capture, {} disc, {} matched vertex variants",
                    reported_capture_loads_, reported_disc_loads_, matched_vertex_variants_);
      }
    }
  }

  void RecordFrameTime() {
    const auto now = std::chrono::steady_clock::now();
    const auto previous = std::exchange(last_presented_, now);
    if (previous == std::chrono::steady_clock::time_point{}) {
      return;
    }
    frame_times_ms_[frame_times_count_++] = std::chrono::duration<double, std::milli>(now - previous).count();
    if (frame_times_count_ != frame_times_ms_.size()) {
      return;
    }
    frame_times_count_ = 0;
    const auto total_ms = std::accumulate(frame_times_ms_.begin(), frame_times_ms_.end(), 0.0);
    std::ranges::sort(frame_times_ms_);
    constexpr size_t count = kFrameTimeSamples;
    const auto late = std::ranges::upper_bound(frame_times_ms_, 100.0);
    REXLOG_INFO("WFC: presentation through swap {}: {} frame intervals, {:.2f} FPS, p50 {:.2f} ms, "
                "p95 {:.2f} ms, p99 {:.2f} ms, max {:.2f} ms, {} over 100 ms",
                frames_, count, count * 1000.0 / total_ms, frame_times_ms_[count / 2 - 1],
                frame_times_ms_[(count * 95 + 99) / 100 - 1], frame_times_ms_[(count * 99 + 99) / 100 - 1],
                frame_times_ms_.back(), frame_times_ms_.end() - late);
  }

  bool ExecutePacketType3_EVENT_WRITE_ZPD(rex::memory::RingBuffer* reader, uint32_t packet,
                                         uint32_t count) override {
    ++occlusion_events_;
    if (!renderer_ || !REXCVAR_GET(occlusion_query_enable) || count != 1) {
      return CommandProcessor::ExecutePacketType3_EVENT_WRITE_ZPD(reader, packet, count);
    }
    const uint32_t address = register_file_->values[gpu::XE_GPU_REG_RB_SAMPLE_COUNT_ADDR] & 0x1FFFFFFF;
    if (!address || (address & 31)) {
      return CommandProcessor::ExecutePacketType3_EVENT_WRITE_ZPD(reader, packet, count);
    }
    const auto* samples = memory_->TranslatePhysical<const gpu::xenos::xe_gpu_depth_sample_counts*>(address);
    auto& render = static_cast<rex::x360::RenderDk&>(*renderer_);
    if (wfc::deko::IsOcclusionPending(*samples)) {
      if (render.WfcEndOcclusion(address)) {
        WriteRegister(gpu::XE_GPU_REG_VGT_EVENT_INITIATOR, reader->ReadAndSwap<uint32_t>() & 0x3F);
        return true;
      }
      ++occlusion_fallbacks_;
      return CommandProcessor::ExecutePacketType3_EVENT_WRITE_ZPD(reader, packet, count);
    }
    const bool handled = CommandProcessor::ExecutePacketType3_EVENT_WRITE_ZPD(reader, packet, count);
    if (handled) {
      render.WfcBeginOcclusion(address);
    }
    return handled;
  }

  void PollOcclusion(bool submit) {
    if (renderer_) {
      static_cast<rex::x360::RenderDk&>(*renderer_).WfcPollOcclusion(submit);
    }
  }

  void PrepareForWait() override { PollOcclusion(true); }
  void OnPrimaryBufferEnd() override { PollOcclusion(false); }

  bool IssueCopy() override {
    if (!renderer_) {
      return false;
    }
    const auto registers = rex::x360::LeerRegistrosCopia(register_file_->values);
    const auto did_copy = renderer_->Copiar(registers);
    const gpu::reg::RB_COPY_CONTROL control{registers.rb_copy_control};
    if (control.copy_src_select < gpu::xenos::kMaxColorRenderTargets &&
        (control.copy_command == gpu::xenos::CopyCommand::kRaw ||
         control.copy_command == gpu::xenos::CopyCommand::kConvert)) {
      const auto source = (registers.rb_color_info[control.copy_src_select] >> 16) & 0xF;
      const gpu::reg::RB_COPY_DEST_INFO destination{registers.rb_copy_dest_info};
      const auto format = uint32_t(destination.copy_dest_format);
      if (resolve_formats_.size() < 64 && resolve_formats_.emplace(source, format).second) {
        REXLOG_INFO("WFC: color resolve {} to {}, exponent {}, processed={}", source, format,
                    int32_t(destination.copy_dest_exp_bias), did_copy);
      }
    }
    if (!first_copy_) {
      first_copy_ = true;
      REXLOG_INFO("WFC: first GPU clear or resolve, processed={}", did_copy);
    }
    return did_copy;
  }

  bool IssueDraw(gpu::xenos::PrimitiveType primitive, uint32_t index_count, IndexBufferInfo*, bool) override {
    if (rex::x360::EsCopia(register_file_->values)) {
      return IssueCopy();
    }
    const auto mode = register_file_->Get<gpu::reg::RB_MODECONTROL>().edram_mode;
    const bool color_draw = mode == gpu::xenos::EdramMode::kColorDepth;
    if (!renderer_ || (!color_draw && mode != gpu::xenos::EdramMode::kDepthOnly)) {
      return true;
    }
    const auto surface = register_file_->Get<gpu::reg::RB_SURFACE_INFO>();
    const auto msaa = surface.msaa_samples;
    if (surface.surface_pitch == 1040 && reported_scene_bins_.size() < 12 &&
        reported_scene_bins_.emplace(bin_select_, bin_mask_, msaa).second) {
      REXLOG_INFO("WFC scene bin state at swap {}: select {:016X}, mask {:016X}, MSAA mode {}",
                  frames_, bin_select_, bin_mask_, uint32_t(msaa));
    }
    if (!vertex_ || (color_draw && !pixel_)) {
      if ((!vertex_ && vertex_key_) || (color_draw && !pixel_ && pixel_key_)) {
        ++missing_shader_draws_;
        if (reported_missing_draws_.size() < 64 && reported_missing_draws_.emplace(vertex_key_, pixel_key_).second) {
          REXLOG_INFO("WFC: untranslated draw VS {:016x}, PS {:016x}, primitive {}, color mask {:04x}, depth {:08x}",
                      vertex_key_, pixel_key_, uint32_t(primitive), register_file_->Get<gpu::reg::RB_COLOR_MASK>().value,
                      register_file_->Get<gpu::reg::RB_DEPTHCONTROL>().value);
        }
      }
      return true;
    }
    if (primitive == gpu::xenos::PrimitiveType::kPointList && reported_point_draws_.size() < 16 &&
        reported_point_draws_.emplace(vertex_key_, pixel_key_).second) {
      REXLOG_INFO("WFC: point draw at swap {} VS {:016X}, PS {:016X}, count {}, size {:08X}, mask {:04X}, depth {:08X}",
                  frames_, vertex_key_, pixel_key_, index_count,
                  register_file_->Get<gpu::reg::PA_SU_POINT_SIZE>().value,
                  register_file_->Get<gpu::reg::RB_COLOR_MASK>().value,
                  register_file_->Get<gpu::reg::RB_DEPTHCONTROL>().value);
    }
    const uint64_t generation = ++draw_generation_;
    const rex::x360::PeticionDibujo draw{
        .registros = register_file_->values,
        .vs = vertex_,
        .ps = pixel_,
        .vs_microcodigo = live_vertex_code_.empty() ? std::span<const uint32_t>(vertex_->microcodigo)
                                                   : std::span<const uint32_t>(live_vertex_code_),
        .generacion_vs = vertex_key_,
        .generacion_constantes_vs = generation,
        .generacion_constantes_ps = generation,
        .generacion_fetch = generation,
        .generacion_encuadre = generation,
    };
    if (renderer_->Dibujar(draw)) {
      if (!first_draw_) {
        first_draw_ = true;
        REXLOG_INFO("WFC: deko3d accepted a shader draw (VS {:016x}, PS {:016x})",
                    vertex_->huella, pixel_ ? pixel_->huella : 0);
      }
    } else if (!first_rejected_draw_) {
      first_rejected_draw_ = true;
      REXLOG_WARN("WFC: deko3d rejected a shader draw (VS {:016x}, PS {:016x})",
                  vertex_->huella, pixel_ ? pixel_->huella : 0);
    }
    // The renderer records skipped draws by cause. Keep processing the ring during bring-up.
    return true;
  }

  gpu::Shader* LoadShader(gpu::xenos::ShaderType type, uint32_t address, const uint32_t* code,
                          uint32_t dwords) override {
    const bool pixel = type == gpu::xenos::ShaderType::kPixel;
    auto*& active = pixel ? pixel_ : vertex_;
    auto& active_key = pixel ? pixel_key_ : vertex_key_;
    active = nullptr;
    active_key = 0;
    if (!pixel) {
      live_vertex_code_.clear();
    }
    if (!dwords || dwords > 0xFFFF) {
      return nullptr;
    }
    const size_t byte_size = size_t(dwords) * sizeof(*code);
    const ShaderKey key{pixel, XXH3_64bits(code, byte_size)};
    active_key = key.second;
    const std::span<const uint32_t> live_code(code, dwords);
    active = capture_shaders_.Find(pixel, key.second, live_code);
    if (!active) {
      active = disc_shaders_.Find(pixel, key.second, live_code, pixel ? 0 : RegisteredVertex(address));
    }
    const bool vertex_alias = !pixel && active && active->huella != key.second;
    if (vertex_alias) {
      live_vertex_code_.resize(dwords);
      std::transform(live_code.begin(), live_code.end(), live_vertex_code_.begin(),
                     [](uint32_t word) { return std::byteswap(word); });
    }

    constexpr size_t capture_limit = 8 * 1024 * 1024;
    constexpr size_t record_header_size = sizeof(uint64_t) + sizeof(uint32_t);
    if (!shader_capture_ || capture_bytes_ + record_header_size + byte_size > capture_limit) {
      return nullptr;
    }
    if (captured_.insert(key).second) {
      if (vertex_alias) {
        ++matched_vertex_variants_;
        REXLOG_DEBUG("WFC: matched live VS {:016x} to disc VS {:016x}", key.second, active->huella);
      }
      if (!active) {
        REXLOG_DEBUG("WFC: captured untranslated {} {:016x}", pixel ? "PS" : "VS", key.second);
      }
      const uint32_t type_and_size = (uint32_t(pixel) << 31) | dwords;
      shader_capture_.write(reinterpret_cast<const char*>(&key.second), sizeof(key.second));
      shader_capture_.write(reinterpret_cast<const char*>(&type_and_size), sizeof(type_and_size));
      shader_capture_.write(reinterpret_cast<const char*>(code), byte_size);
      shader_capture_.flush();
      capture_bytes_ += record_header_size + byte_size;
    }
    return nullptr;
  }

  std::unique_ptr<rex::x360::DestinosNativos> renderer_;
  wfc::ShaderLibrary capture_shaders_;
  wfc::ShaderLibrary disc_shaders_;
  std::vector<uint32_t> live_vertex_code_;
  const rex::x360::EntradaShader* vertex_ = nullptr;
  const rex::x360::EntradaShader* pixel_ = nullptr;
  std::ofstream shader_capture_;
  std::set<ShaderKey> captured_;
  std::set<std::pair<uint32_t, uint32_t>> resolve_formats_;
  std::set<std::pair<uint64_t, uint64_t>> reported_missing_draws_;
  std::set<std::pair<uint64_t, uint64_t>> reported_point_draws_;
  std::set<std::tuple<uint64_t, uint64_t, gpu::xenos::MsaaSamples>> reported_scene_bins_;
  size_t capture_bytes_ = 0;
  size_t reported_capture_loads_ = 0;
  size_t reported_disc_loads_ = 0;
  size_t matched_vertex_variants_ = 0;
  uint64_t draw_generation_ = 0;
  uint64_t vertex_key_ = 0;
  uint64_t pixel_key_ = 0;
  uint64_t frames_ = 0;
  static constexpr size_t kFrameTimeSamples = 120;
  std::chrono::steady_clock::time_point last_presented_{};
  std::array<double, kFrameTimeSamples> frame_times_ms_{};
  size_t frame_times_count_ = 0;
  uint64_t missing_shader_draws_ = 0;
  uint32_t occlusion_events_ = 0;
  uint32_t occlusion_fallbacks_ = 0;
  std::array<uint64_t, 4> occlusion_reported_{};
  bool display_gamma_dirty_ = false;
  bool display_gamma_active_ = false;
  bool first_swap_ = false;
  bool first_present_ = false;
  bool first_copy_ = false;
  bool first_draw_ = false;
  bool first_rejected_draw_ = false;
};

class SwitchGraphicsSystem final : public gpu::GraphicsSystem {
 public:
  std::string name() const override { return "WFC deko3d"; }

 private:
  void CreateProvider(bool) override {
    provider_ = rex::deko3d::ProveedorDeko3d::Crear();
  }

  std::unique_ptr<gpu::CommandProcessor> CreateCommandProcessor() override {
    return std::make_unique<SwitchCommandProcessor>(this);
  }
};

}  // namespace

void RegisterSwitchVertexShader(uint32_t object, uint32_t physical_copy) {
  // The 9328 WFC XEX copies the virtual part to object + 0x368 and passes
  // the newly allocated physical part in r4. PM4 uses its physical address.
  auto* kernel = REX_KERNEL_STATE();
  if (!kernel || !object || object > UINT32_MAX - 0x368 || !physical_copy) {
    return;
  }
  auto& memory = *kernel->memory();
  const uint32_t container = object + 0x368;
  if (!ReadableGuestRange(memory, container, 36)) {
    return;
  }
  const auto field = [&memory](uint32_t address) {
    return rex::memory::load_and_swap<uint32_t>(memory.TranslateVirtual(address));
  };
  if (field(container) != 0x102A1101) {
    return;
  }
  const uint32_t virtual_bytes = field(container + 4);
  const uint32_t physical_bytes = field(container + 8);
  const uint32_t header = field(container + 24);
  if (header < 36 || uint64_t(header) + 8 > virtual_bytes ||
      uint64_t(container) + header + 8 > (1ull << 32) ||
      !ReadableGuestRange(memory, container + header, 8)) {
    return;
  }
  const uint32_t offset = field(container + header);
  const uint32_t size = field(container + header + 4);
  if (!size || size > 0xFFFF * 4 || size % 12 || offset % 4 ||
      uint64_t(offset) + size > physical_bytes || physical_copy > UINT32_MAX - offset) {
    return;
  }
  const uint32_t address = physical_copy + offset;
  const uint32_t gpu_address = memory.GetPhysicalAddress(address);
  if (gpu_address == UINT32_MAX || !ReadableGuestRange(memory, address, size)) {
    return;
  }
  const uint64_t key = XXH3_64bits(memory.TranslateVirtual(address), size);
  const std::lock_guard lock(registered_vertices_mutex);
  registered_vertices[gpu_address & 0x1FFFFFFF] = key;
}

std::unique_ptr<rex::system::IGraphicsSystem> CreateSwitchGraphicsSystem() {
  return std::make_unique<SwitchGraphicsSystem>();
}
