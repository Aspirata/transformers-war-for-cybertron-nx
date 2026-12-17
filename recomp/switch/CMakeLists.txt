cmake_minimum_required(VERSION 3.25)
project(wfc_switch LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_subdirectory("${REXSDK_DIR}" rexglue-sdk EXCLUDE_FROM_ALL)
include("${REXSDK_DIR}/cmake/rexglue_helpers.cmake")

# The SDK's cabextract path contains symlinks, which Windows Git and ZIP
# extraction can materialize as text files. Use their real source location.
set(mspack_sources "${REXSDK_DIR}/thirdparty/libmspack/libmspack/mspack")
set_property(TARGET mspack PROPERTY SOURCES "${mspack_sources}/lzxd.c")
target_include_directories(mspack BEFORE PUBLIC "${mspack_sources}")

include(generated/default/sources.cmake)

add_library(wfc_guest OBJECT ${GENERATED_SOURCES})
target_link_libraries(wfc_guest PRIVATE rex::runtime)
target_include_directories(wfc_guest PRIVATE "${REXSDK_DIR}/switch_compat")
target_compile_options(wfc_guest PRIVATE -g0)
rexglue_apply_target_settings(wfc_guest)
target_precompile_headers(wfc_guest PRIVATE generated/default/wfc_pch.h)
# These units contain more than 100,000 entries and run only at startup.
set_source_files_properties(
    generated/default/wfc_init.cpp generated/default/wfc_register.cpp
    PROPERTIES COMPILE_OPTIONS -O1 SKIP_PRECOMPILE_HEADERS ON)

add_executable(wfc src/main.cpp src/graphics.cpp)
option(WFC_CAPTURE_INTRO_FRAMES "Capture Autobot intro render stages (synchronous GPU readback)" OFF)
option(WFC_GPU_DIAGNOSTICS "Sample frame pixels and profile individual GPU draws" "$ENV{WFC_GPU_DIAGNOSTICS}")
option(WFC_RENDER_TRACE "Time CPU draw stages and save command delivery traces" "$ENV{WFC_RENDER_TRACE}")
if(WFC_RENDER_TRACE)
    target_compile_definitions(wfc PRIVATE WFC_RENDER_TRACE)
    target_compile_definitions(rexgpu-xenos PRIVATE WFC_RENDER_TRACE)
endif()
set(wfc_profile_seconds 0)
if(WFC_GPU_DIAGNOSTICS OR WFC_CAPTURE_INTRO_FRAMES)
    target_compile_definitions(wfc PRIVATE WFC_GPU_DIAGNOSTICS)
    set(wfc_profile_seconds 20)
endif()
target_include_directories(wfc PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${REXSDK_DIR}/switch_compat")
target_compile_definitions(wfc PRIVATE WFC_BUILD_ATTEMPT=${WFC_BUILD_ATTEMPT})
if(WFC_CAPTURE_INTRO_FRAMES)
    target_compile_definitions(wfc PRIVATE WFC_CAPTURE_INTRO_FRAMES)
endif()
target_sources(libavutil PRIVATE "${REXSDK_DIR}/thirdparty/FFmpeg/libavutil/lzo.c")
target_link_libraries(wfc PRIVATE wfc_guest rex::runtime libavutil)
rexglue_apply_target_settings(wfc)
rexglue_configure_target(wfc GPU_PLUGINS xenos)
rexglue_switch_add_deko3d(wfc)

set(WFC_SWITCH_SECTION_ORDER "" CACHE FILEPATH "Optional profile-based Switch linker section order")
if(WFC_SWITCH_SECTION_ORDER)
    target_link_options(wfc PRIVATE "LINKER:--section-ordering-file=${WFC_SWITCH_SECTION_ORDER}")
    set_property(TARGET wfc APPEND PROPERTY LINK_DEPENDS "${WFC_SWITCH_SECTION_ORDER}")
endif()

# Generate narrow source overrides without modifying the pinned SDK checkout.
function(wfc_overlay_sdk_file original overlay)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
    file(READ "${original}" patched)
    set(arg 2)
    while(arg LESS ARGC)
        set(expected "${ARGV${arg}}")
        math(EXPR arg "${arg} + 1")
        set(replacement "${ARGV${arg}}")
        math(EXPR arg "${arg} + 1")
        string(FIND "${patched}" "${expected}" position)
        if(position EQUAL -1)
            message(FATAL_ERROR "The pinned SDK source no longer matches the WFC overlay in ${original}")
        endif()
        string(REPLACE "${expected}" "${replacement}" patched "${patched}")
    endwhile()
    file(CONFIGURE OUTPUT "${overlay}" CONTENT "@patched@" @ONLY)
endfunction()

set(deko_draws "${REXSDK_DIR}/src/x360/deko/dibujos.cpp")
set(wfc_sdk_overlay "${CMAKE_CURRENT_BINARY_DIR}/wfc-sdk-overlay")

set(WFC_SWITCH_PS_INPUTS "$ENV{WFC_SWITCH_PS_INPUTS}" CACHE FILEPATH "Precomputed WFC pixel shader input mask table")
if(WFC_SWITCH_PS_INPUTS)
    configure_file("${WFC_SWITCH_PS_INPUTS}" "${wfc_sdk_overlay}/wfc-ps-inputs.inc" COPYONLY)
    set_property(SOURCE "${wfc_sdk_overlay}/dibujos.cpp" APPEND PROPERTY COMPILE_DEFINITIONS WFC_HAS_PS_INPUTS)
endif()

set(WFC_SWITCH_GAMMA_PROGRAMS "$ENV{WFC_SWITCH_GAMMA_PROGRAMS}" CACHE FILEPATH "Exact WFC gamma shader variants")
option(WFC_MENU_PROBE "Compare optimized menu shaders and record material masks" "$ENV{WFC_MENU_PROBE}")
if(WFC_MENU_PROBE)
    set_property(SOURCE "${wfc_sdk_overlay}/dibujos.cpp" "${wfc_sdk_overlay}/destinos.cpp"
                 APPEND PROPERTY COMPILE_DEFINITIONS WFC_MENU_PROBE)
endif()
if(WFC_SWITCH_GAMMA_PROGRAMS)
    configure_file("${WFC_SWITCH_GAMMA_PROGRAMS}" "${wfc_sdk_overlay}/wfc-gamma-programs.inc" COPYONLY)
    set_property(SOURCE "${wfc_sdk_overlay}/dibujos.cpp" APPEND PROPERTY COMPILE_DEFINITIONS WFC_HAS_GAMMA_PROGRAMS)
endif()

# The geometry program is independent of the game's shader pack.
find_program(WFC_UAM NAMES uam HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
set(rectangle_shader "${CMAKE_CURRENT_SOURCE_DIR}/src/rectangle.geom")
set(rectangle_dksh "${wfc_sdk_overlay}/rectangle.dksh")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rectangle_shader}")
file(MAKE_DIRECTORY "${wfc_sdk_overlay}")
execute_process(COMMAND "${WFC_UAM}" -s geom -o "${rectangle_dksh}" "${rectangle_shader}"
    COMMAND_ERROR_IS_FATAL ANY)
file(READ "${rectangle_dksh}" rectangle_hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," rectangle_bytes "${rectangle_hex}")
file(CONFIGURE OUTPUT "${wfc_sdk_overlay}/wfc-rectangle-dksh.h"
    CONTENT "inline constexpr unsigned char kWfcRectangleDksh[] = {@rectangle_bytes@};\n" @ONLY)

# The game uses all 256 Xenos pixel constants.
wfc_overlay_sdk_file("${deko_draws}" "${wfc_sdk_overlay}/dibujos.cpp"
    [=[  // Stage times (ns_etapas_),]=]
    [=[#ifdef WFC_RENDER_TRACE
  // Stage times (ns_etapas_),]=]
    [=[    espera_etapa = espera;
  };]=]
    [=[    espera_etapa = espera;
  };
#else
  constexpr auto cortar_etapa = [](uint32_t) {};
#endif]=]
    [=[      if (!(fotograma_ <= cache.valido_hasta && cache.generacion == generacion_texturas_ &&]=]
    [=[      if (!(fotograma_ <= cache.valido_hasta && cache.generacion == generacion_texturas_ &&
            (!cache.wfc_atlas_work || cache.wfc_atlas_work == trabajo_) &&]=]
    [=[        cache.generacion = generacion_texturas_;]=]
    [=[        cache.generacion = generacion_texturas_;
        cache.wfc_atlas_work = (fetch[1] & 63) == 2 && ancho == 1024 && alto == 1024 ? trabajo_ : 0;]=]
    "#include <rex/x360/deko/render.h>"
    "#include <rex/x360/deko/render.h>\n#include <rex/filesystem.h>\n#include \"src/offline-dksh.h\"\n#include \"feed-trace.h\""
    [=[    info.interpoladores = deko::SpirvAGlsl(entrada.spirv, 0).interpoladores;]=]
    [=[#ifdef WFC_HAS_PS_INPUTS
    struct PixelInputs { uint64_t hash; uint32_t mask; };
    static constexpr PixelInputs inputs[] = {
#include "wfc-ps-inputs.inc"
    };
    const auto found = std::ranges::lower_bound(inputs, info.huella, {}, &PixelInputs::hash);
    if (found != std::end(inputs) && found->hash == info.huella) {
      info.interpoladores = found->mask;
      static uint32_t first_uses = 0;
      ++first_uses;
      if ((first_uses & (first_uses - 1)) == 0) {
        REXLOG_INFO("WFC: used offline input masks for {} first-use pixel shaders", first_uses);
      }
    } else
#endif
    {
      info.interpoladores = deko::SpirvAGlsl(entrada.spirv, 0).interpoladores;
    }]=]
    [=[uint32_t variante_ps) {
  InfoShader& info = InfoDe(entrada);]=]
    [=[uint32_t variante_ps, uint32_t gamma_mask, uint32_t gamma_high, bool reference) {
  InfoShader& info = InfoDe(entrada);]=]
    [=[  const ClaveCargado clave{&entrada, espec, variante};]=]
    [=[  uint32_t loaded_spec = espec;
#ifdef WFC_HAS_GAMMA_PROGRAMS
  std::span<const uint8_t> gamma_program;
#ifdef WFC_MENU_PROBE
  if (!entrada.vertices) wfc_menu_probe_.Observe(fotograma_, info.huella, espec, variante, gamma_mask, gamma_high);
#endif
#ifdef WFC_HAS_PLANET_GAMMA_PROGRAMS
  // Older includes also carry the material that mismatched in run 106.
  if (!reference && !entrada.vertices && !variante && !espec && info.huella == 0x65E75EE8C41ECFD9ull &&
      gamma_mask == 0x77777770u && gamma_high == 7) {
    gamma_program = WfcPlanetGammaProgram(info.huella, gamma_mask, gamma_high);
    if (!gamma_program.empty()) loaded_spec = 0x80000000u;
  }
#endif
#ifdef WFC_HAS_MENU_GAMMA_PROGRAMS
  // Older includes also contain two programs that darkened the menu in run 103.
  // Restrict selection here too, and keep the dynamic cache entry separate.
  if (!reference && !entrada.vertices && !variante && !espec && !gamma_mask && !gamma_high &&
      (info.huella == 0x47EDB872AB95A093ull || info.huella == 0x087231D16206E0E0ull)) {
    gamma_program = WfcMenuGammaProgram(info.huella, espec);
    if (!gamma_program.empty()) loaded_spec = 0x80000000u | espec;
  }
#endif
  if (!entrada.vertices && espec == 0x400 && variante == 0) {
    uint32_t cache_mask = gamma_mask;
    if (info.huella == 0x742EBFDF74CC0E7Cull && gamma_mask) {
      gamma_program = WfcGammaProgram(gamma_mask);
    }
#ifdef WFC_HAS_MATERIAL_GAMMA_PROGRAMS
    if (info.huella == 0xF55E923E57E5CE04ull) {
#ifdef WFC_HAS_CAMPAIGN_GAMMA_PROGRAM
      gamma_program = WfcCampaignGammaProgram(gamma_mask, gamma_high);
      // The upper-word variants only occupy keys 0x0000 through 0xffff.
      cache_mask = 0x10000u;
#endif
      if (gamma_program.empty()) {
        cache_mask = gamma_high;
        gamma_program = WfcMaterialGammaProgram(gamma_high);
      }
    }
#endif
    if (!gamma_program.empty()) {
      // The pinned module only consumes specialization bits 0x70402.
      loaded_spec = 0x80000000u | cache_mask;
    }
  }
#endif
  const ClaveCargado clave{&entrada, loaded_spec, variante};]=]
    [=[auto cargar = [&](const std::vector<uint8_t>& dksh)]=]
    [=[auto cargar = [&](std::span<const uint8_t> dksh)]=]
    [=[  if (const std::vector<uint8_t>* dksh = cache_.Buscar(clave_cache)) {]=]
    [=[#ifdef WFC_HAS_GAMMA_PROGRAMS
  if (!gamma_program.empty()) {
    if (const auto* shader = cargar(gamma_program)) {
      REXLOG_INFO("WFC: loaded HDR gamma variant, live masks {:08X}/{:08X} for PS {:016X}, key {:08X}",
                  gamma_mask, gamma_high, info.huella, loaded_spec);
      return shader;
    }
    cargados_.erase(clave);
  }
#endif
  if (const std::vector<uint8_t>* dksh = cache_.Buscar(clave_cache)) {]=]
    [=[ShaderDe(*ps, especializacion, 0, variante_ps)]=]
    [=[ShaderDe(*ps, especializacion, 0, variante_ps, compartidas[124], compartidas[125])]=]
    [=[// ---- Shaders]=]
    [=[// ---- Shaders
#ifdef WFC_HAS_GAMMA_PROGRAMS
#include "wfc-gamma-programs.inc"
#endif]=]
    [=[  ns_grabando_ += deko::AhoraNs() - inicio_ns - (nucleo_.NsEsperandoValla() - espera_inicio_ns);
  return true;]=]
    [=[  ns_grabando_ += deko::AhoraNs() - inicio_ns - (nucleo_.NsEsperandoValla() - espera_inicio_ns);
  const uint64_t work_draws = dibujados_ - wfc_work_first_draw_;
  // After the first submission, only split jobs that have accumulated main HDR color draws.
  const bool hdr_color_draw = wfc_hdr && (mascaras & 0xF) != 0;
  if (hdr_color_draw) {
    ++wfc_work_hdr_draws_;
  }
  const bool first_check = wfc_early_submits_this_frame_ == 0 &&
                           work_draws >= 128 && work_draws % 64 == 0;
  // Only extend the second batch if no ordinary job boundary has intervened.
  const bool follows_second = wfc_early_submits_this_frame_ == 2 &&
                              trabajo_ - 1 == wfc_last_early_work_;
  // This campaign draw alone covered nearly the entire 1040x592 target in run 088.
  // Let it start while the worker records the remaining HDR draws.
  const bool hdr_lead = wfc_early_submits_this_frame_ == 1 && hdr_color_draw &&
                        wfc_work_hdr_draws_ < 64 && cuenta == 2880 && ps &&
                        p.vs->huella == 0x3111ED7E5B35D84Dull && ps->huella == 0xBBE3ED96B46E3B44ull;
  const bool hdr_check = (wfc_early_submits_this_frame_ == 1 || follows_second) &&
                         hdr_color_draw && wfc_work_hdr_draws_ % 64 == 0;
  if ((first_check || hdr_lead || hdr_check) &&
      trabajo_ > 1 && !cielo_pendiente_ && wfc_active_query_address_ == UINT32_MAX &&
      nucleo_.TrabajoAbierto() && nucleo_.TrabajoTerminado(trabajo_ - 1)) {
    wfc_last_early_work_ = trabajo_;
    ++wfc_early_submits_this_frame_;
    ++wfc_early_submits_total_;
    wfc::feed::Mark(wfc::feed::Early, trabajo_, fotograma_, work_draws);
    if (hdr_lead) {
      wfc::feed::Mark(wfc::feed::HdrLead, trabajo_, fotograma_, wfc_work_hdr_draws_);
    }
    // Rotate through the normal fenced slots, including state rebind and resource lifetime handling.
    CerrarTrabajo();
    AsegurarTrabajo();
  }
  return true;]=]
    "constexpr uint32_t kUboBytesPs = 224 * 16;" "constexpr uint32_t kUboBytesPs = 256 * 16;"
    "constexpr uint32_t kUboBytesCompartidas = 31 * 16;" "constexpr uint32_t kUboBytesCompartidas = 32 * 16;"
    [=[  static const bool en_fondo = REXCVAR_GET(nfsmw_dk_compilar_en_fondo);]=]
    [=[  static auto wfc_offline = [] {
    wfc::OfflineDksh cache(rex::filesystem::GetExecutableFolder() / "cache" / "wfc-offline.dksh");
    if (cache.size()) {
      REXLOG_INFO("WFC: indexed {} offline DKSH variants", cache.size());
    }
    return cache;
  }();
  // A complete vertex output set preserves every input of the selected PS.
  // Early depth is optional. Keep all other pixel variant bits intact.
  const uint32_t general = entrada.vertices ? kTodasLasSalidas : variante & ~kVarianteZTemprana;
  for (const auto candidate : {variante, general}) {
    auto dksh = wfc_offline.Read(info.huella, espec, candidate);
    if (!dksh.empty()) {
      if (const auto* shader = cargar(dksh)) {
        ++aciertos_cache_;
        return shader;
      }
      cargados_.erase(clave);
    }
    if (variante == general) {
      break;
    }
  }
  static const bool en_fondo = REXCVAR_GET(nfsmw_dk_compilar_en_fondo);]=]
    [=[  if (!entrada.vertices && variante_ps && en_fondo) {]=]
    [=[  if (!entrada.vertices && variante_ps && en_fondo &&
      !(variante_ps & wfc::deko::kColorExponentMask)) {]=]
    [=[  const deko::Compilador::Resultado r = compilador_.Compilar(entrada.vertices, g.glsl);]=]
    [=[  if (!entrada.vertices && (variante_ps & wfc::deko::kColorExponentMask)) {
    wfc::deko::ApplyColorExponents(g.glsl, variante_ps);
  }
  const deko::Compilador::Resultado r = compilador_.Compilar(entrada.vertices, g.glsl);]=]
    [=[  uint32_t variante_ps = clase.variante;]=]
    [=[  uint32_t variante_ps = clase.variante;
  for (uint32_t target = 0; target < 4; ++target) {
    if (claves[target]) {
      variante_ps |= wfc::deko::ColorExponentKey(r[kInfoColor[target]], target);
    }
  }
  if (!wfc_reported_color_exponent_ && (variante_ps & wfc::deko::kColorExponentMask)) {
    wfc_reported_color_exponent_ = true;
    REXLOG_INFO("WFC: applied color exponents [{}, {}, {}, {}] (PS {:016X})",
                wfc::deko::ColorExponent(variante_ps, 0), wfc::deko::ColorExponent(variante_ps, 1),
                wfc::deko::ColorExponent(variante_ps, 2), wfc::deko::ColorExponent(variante_ps, 3), ps->huella);
  }]=]
    [=[    imagenes[4] = DestinoProfundidad(uint32_t(claves[4] >> 24) & 0xFFF, uint32_t(claves[4] >> 16) & 0x1, pitch);
    if (!imagenes[4]) {
      return Rechazar(41, "no hay destino de profundidad");
    }
  }]=]
    [=[    const uint32_t scene_depth_mode = uint32_t(claves[4] >> 17) & 3;
    imagenes[4] = DestinoProfundidad(uint32_t(claves[4] >> 24) & 0xFFF, uint32_t(claves[4] >> 16) & 0x1,
                                    pitch, scene_depth_mode);
    if (!imagenes[4]) {
      return Rechazar(41, "no hay destino de profundidad");
    }
    uint64_t& cleared_frame = wfc_scene_depth_frames_[scene_depth_mode];
    if (wfc::deko::IsSceneReverseDepth(uint32_t(claves[4] >> 24) & 0xFFF,
                                      uint32_t(claves[4] >> 16) & 0x1, pitch) &&
        cleared_frame != fotograma_) {
      cleared_frame = fotograma_;
      ImagenDk& imagen = *imagenes[4];
      imagen.contenido_invalido = false;
      imagen.borrado_z = 0.0f;
      imagen.borrado_estencil = 0;
      imagen.borrado_pendiente = true;
      borrado_previo_[imagen.serie] = {0, dibujados_};
      ++borrados_profundidad_;
      if (fotograma_ % 120 == 0) {
        REXLOG_INFO("WFC: cleared reused scene depth on frame {} (MSAA mode {})", fotograma_, scene_depth_mode);
      }
    }
  }]=]
    [=[    claves[4] = (uint64_t(1) << 62) | (uint64_t(info & 0xFFF) << 24) | (uint64_t((info >> 16) & 0x1) << 16) | pitch;]=]
    [=[    const uint32_t depth_base = info & 0xFFF;
    const uint32_t depth_format = (info >> 16) & 1;
    const uint32_t scene_depth_mode =
        wfc::deko::SceneDepthMode(depth_base, depth_format, pitch, r[gr::XE_GPU_REG_RB_SURFACE_INFO]);
    claves[4] = (uint64_t(1) << 62) | (uint64_t(depth_base) << 24) | (uint64_t(scene_depth_mode) << 17) |
                (uint64_t(depth_format) << 16) | pitch;]=]
    [=[  if (vacio) {
    return true;  // empty viewport or scissor
  }]=]
    [=[  if (vacio) {
    return true;  // empty viewport or scissor
  }
  const bool wfc_hdr = claves[0] && wfc::deko::FrameProbe::IsSceneTarget(
      uint32_t(claves[0] >> 24) & 0xFFF, pitch, uint32_t(claves[0] >> 16) & 0xF);
  const uint32_t wfc_depth_info = r[gr::XE_GPU_REG_RB_DEPTH_INFO];
  const bool wfc_scene_z = claves[4] &&
      wfc::deko::IsSceneReverseDepth(wfc_depth_info & 0xFFF, (wfc_depth_info >> 16) & 1, pitch);
  const bool wfc_mask_draw = claves[0] && pitch == 560 && ((claves[0] >> 24) & 0xFFF) == 0x085;
  const bool wfc_mask_depth_draw = claves[4] && pitch == 560 && wfc_depth_info == 0x00010000;
  const bool wfc_shadow_mask_init = ps && wfc::deko::IsShadowMaskInit(
      p.vs->huella, ps->huella, pitch, r[kInfoColor[0]], mascaras, control_profundidad, r[kMezcla[0]]);
  const bool wfc_shadow_stencil_clear = wfc_mask_depth_draw && !ps &&
      wfc::deko::IsShadowStencilClear(p.vs->huella, mascaras, control_profundidad) &&
      tijera.x == 0 && tijera.y == 0 && tijera.width >= wfc::deko::kShadowMaskWidth &&
      tijera.height >= wfc::deko::kShadowMaskHeight;
  const bool wfc_atlas_projection = wfc_mask_draw && ps && ps->huella == 0x1E5DF3EC4FDECE1Full &&
      (r[gr::XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 7] & 0x1FFFF000) == wfc::deko::kShadowAtlasAddress;
#ifdef WFC_CAPTURE_INTRO_FRAMES
  if (wfc_hdr && ps && p.vs->huella == 0x84C995F04DC5B9E6ull && ps->huella == 0x7318722184AEFA5Bull) {
    wfc_frame_capture_.ObserveIntro(fotograma_);
  }
#endif
  if ((wfc_hdr || wfc_scene_z || wfc_mask_draw || wfc_mask_depth_draw) &&
      (wfc_frame_capture_.Active(fotograma_) || wfc_frame_capture_.Begin(fotograma_))) {
    const wfc::deko::FrameCapture::DrawState state{
        claves[0] ? r[kInfoColor[0]] : 0xFFFFFFFFu, mascaras, control_profundidad,
        r[gr::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL], r[gr::XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR],
        r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL], r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR],
        r[gr::XE_GPU_REG_SQ_PROGRAM_CNTL], r[gr::XE_GPU_REG_SQ_CONTEXT_MISC], r[kMezcla[0]],
        r[gr::XE_GPU_REG_RB_SURFACE_INFO],
    };
    if (wfc_frame_capture_.TraceDraw(state)) {
      REXLOG_INFO("WFC frame {} scene draw VS {:016X} PS {:016X} RT0 {:08X} mask {:04X} depth {:08X} "
                  "screen {:08X}/{:08X} window {:08X}/{:08X} SQ {:08X}/{:08X} blend {:08X}, "
                  "host viewport ({},{}) {}x{}, scissor ({},{}) {}x{}, MSAA mode {}, depth target {:08X}",
                  fotograma_, p.vs->huella, ps ? ps->huella : 0, state[0], state[1], state[2], state[3],
                  state[4], state[5], state[6], state[7], state[8], state[9],
                  viewport[0], viewport[1], viewport[2], viewport[3], tijera.x, tijera.y, tijera.width, tijera.height,
                  (state[10] >> 16) & 3, claves[4] ? wfc_depth_info : 0xFFFFFFFFu);
    }
  }]=]
    [=[  if (nucleo_.SubidaLibre() < necesarios) {
    CambiarDeRanura();
  }

  // --- Render targets]=]
    [=[  if (wfc_scene_depth_merged_frame_ == fotograma_ &&
      wfc_post_hdr_depth_frame_ != fotograma_ &&
      wfc::deko::IsPostHdrSceneDepthConsumer(claves[0], claves[4], control_profundidad)) {
    WfcPopulatePostHdrDepth();
  }
  if (nucleo_.SubidaLibre() < necesarios) {
    CambiarDeRanura();
  }

  // --- Render targets]=]
    [=[  // --- Specialization and shared constants]=]
    [=[  if (wfc_velocity_clear_frame_ != fotograma_ && ps && claves[0] &&
      wfc::deko::IsSceneVelocityPass(ps->huella, pitch, r[kInfoColor[0]],
                                    r[gr::XE_GPU_REG_RB_SURFACE_INFO], wfc_depth_info,
                                    mascaras, control_profundidad) &&
      tijera.x == 0 && tijera.y == 0 && tijera.width == 1040 && tijera.height == 592) {
    // Unwritten pixels must fall back to motion reconstructed from current scene depth.
    AntesDe3D();
    dkCmdBufSetScissors(cmd, 0, &tijera, 1);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_R | DkColorMask_G, 0.0f, 0.0f, 0.0f, 0.0f);
    borrado_previo_.erase(imagenes_pase_[0]->serie);
    g_.valido = false;
    wfc_velocity_clear_frame_ = fotograma_;
    if (wfc_frame_capture_.Active(fotograma_)) {
      REXLOG_INFO("WFC frame {} cleared motion vectors before velocity VS {:016X} PS {:016X}",
                  fotograma_, p.vs->huella, ps->huella);
    }
  }

  if (wfc_shadow_atlas_needs_clear_ && claves[4] && wfc::deko::IsShadowAtlasDepthWrite(
          wfc_depth_info, pitch, (r[gr::XE_GPU_REG_RB_SURFACE_INFO] >> 16) & 3u, mascaras, control_profundidad)) {
    // The projected map has been consumed. Start the next map without depth from the previous light.
    AntesDe3D();
    const DkScissor atlas_area{0, 0, wfc::deko::kShadowAtlasSize, wfc::deko::kShadowAtlasSize};
    dkCmdBufSetScissors(cmd, 0, &atlas_area, 1);
    dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0, 0);
    g_.valido = false;
    wfc_shadow_atlas_needs_clear_ = false;
    if (wfc_frame_capture_.Trace(fotograma_)) {
      REXLOG_INFO("WFC frame {} reset reused shadow atlas depth before caster VS {:016X}, depth control {:08X}",
                  fotograma_, p.vs->huella, control_profundidad);
    }
  }

  // --- Specialization and shared constants]=]
    [=[  uint32_t especializacion = entrada->especializacion;]=]
    [=[  uint32_t especializacion = entrada->especializacion;
  if (compartidas[124] || compartidas[125]) {
    especializacion |= wfc::deko::kSpecTextureGamma;
  }]=]
    [=[  cortar_etapa(1);
  // --- Upload space for everything this draw needs from here on, all in one slot]=]
    [=[  if (ps && n_texturas && wfc::deko::FrameProbe::IsSceneTarget(uint32_t(claves[0] >> 24) & 0xFFF, pitch,
                                                         uint32_t(claves[0] >> 16) & 0xF)) {
    WfcBindNeutralLightMask(r, *ps, texturas);
    // HLSL reads two words at byte 496, one four-bit result mask per sampler.
    for (const auto& sampler : ps->samplers) {
      const auto* fetch = r + gr::XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + sampler.registro * 6;
      const uint32_t gamma = wfc::deko::TextureGammaMask(fetch[0], fetch[3]);
      compartidas[124 + sampler.registro / 8] |= gamma << (4 * (sampler.registro % 8));
    }
    if ((compartidas[124] || compartidas[125]) &&
        (!wfc_reported_texture_gamma_ ||
         (wfc_texture_gamma_frame_ != fotograma_ && wfc_frame_capture_.Active(fotograma_)))) {
      wfc_reported_texture_gamma_ = true;
      wfc_texture_gamma_frame_ = fotograma_;
      REXLOG_INFO("WFC frame {} HDR material texture gamma, PS {:016X}, masks {:08X}/{:08X}",
                  fotograma_, ps->huella, compartidas[124], compartidas[125]);
    }
  }
  cortar_etapa(1);
  // --- Upload space for everything this draw needs from here on, all in one slot]=]
    [=[      if (con_indices) {
        dkCmdBufDrawIndexed(cmd, primitiva, n_indices, 1, 0, -int32_t(vmin), 0);
      } else {
        dkCmdBufDraw(cmd, primitiva, cuenta, 1, 0, 0);
      }
      if (marcar) {]=]
    [=[      if (k + 1 == n_veces && ps && wfc_frame_capture_.Active(fotograma_)) {
        WfcCaptureShaderInputs(r, *ps, p.vs->huella);
        if (ps->huella == 0x47BC429554F5829Cull) {
          WfcCaptureLightMask(r);
        } else if (ps->huella == 0x1E5DF3EC4FDECE1Full) {
          WfcTraceShadowInputs(r);
        }
      }
      const bool hdr_draw = k + 1 == n_veces && ps && (mascaras & 7) &&
          wfc::deko::FrameProbe::IsSceneTarget(uint32_t(claves[0] >> 24) & 0xFFF, pitch,
                                               uint32_t(claves[0] >> 16) & 0xF);
      const bool trace_edge = hdr_draw && fotograma_ >= 900 && wfc_frame_capture_.Active(fotograma_) &&
                              wfc_hdr_edge_trace_.Open() &&
                              imagenes_pase_[0]->formato == DkImageFormat_RGBA16_Float &&
                              imagenes_pase_[0]->alto >= 592;
      if (trace_edge && wfc_hdr_edge_trace_.Empty()) {
        wfc_hdr_edge_trace_.Sample(nucleo_, imagenes_pase_[0]->imagen);
      }
      const bool probe_draw = hdr_draw && wfc_frame_probe_.BeginDraw(nucleo_, fotograma_, p.vs->huella, ps->huella,
                                     elementos, r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL], control_profundidad);
      bool paired = false;
#if defined(WFC_MENU_PROBE) && (defined(WFC_HAS_MENU_GAMMA_PROGRAMS) || defined(WFC_HAS_PLANET_GAMMA_PROGRAMS))
      if (ps && wfc_menu_probe_.Wants(fotograma_, ps->huella) && !marcar && !variante_ps &&
          claves[0] && !claves[1] && !claves[2] && !claves[3] && !(mascaras & 0xFFF0) &&
          wfc_active_query_address_ == UINT32_MAX && !wfc_shadow_stencil_clear) {
        const bool post = repetible && !claves[4] && elementos <= 6 && (mascaras & 7) == 7 &&
                          !compartidas[124] && !compartidas[125];
        // The pinned opaque shader only writes color. With GEQUAL, the same
        // geometry can pass at the winning depth again. Never replay a query.
        const bool material = hdr_draw && claves[4] && con_indices && mascaras == 0xF &&
            control_profundidad == 0x00700766 && !g_.color.blendEnableMask &&
            g_.profundidad.depthCompareOp == DkCompareOp_Gequal && !g_.profundidad.stencilTestEnable &&
            compartidas[124] == 0x77777770u && compartidas[125] == 7 &&
            ps->huella == 0xD4CD0BCE46E888B1ull && elementos == 33114;
        const auto* original = (post || material) ?
            ShaderDe(*ps, especializacion, 0, variante_ps, compartidas[124], compartidas[125], true) : nullptr;
        if (original && original != fs) {
          nucleo_.InvalidarCodigoSiHaceFalta();
          const auto& target = *imagenes_pase_[0];
          paired = wfc_menu_probe_.Compare(nucleo_, InfoDe(*ps).huella, target.imagen, target.formato,
              target.ancho, target.alto, tijera, [&](bool reference) {
                const DkShader* stages[] = {vs, reference ? original : fs, gs};
                dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, stages, gs ? 3 : 2);
                if (con_indices) {
                  dkCmdBufDrawIndexed(cmd, primitiva, n_indices, 1, 0, -int32_t(vmin), 0);
                } else {
                  dkCmdBufDraw(cmd, primitiva, cuenta, 1, 0, 0);
                }
              });
        }
      }
#endif
      if (wfc_shadow_stencil_clear) {
        const uint32_t stencil = r[gr::XE_GPU_REG_RB_STENCILREFMASK];
        const DkScissor area{0, 0, wfc::deko::kShadowMaskWidth, wfc::deko::kShadowMaskHeight};
        dkCmdBufSetScissors(cmd, 0, &area, 1);
        dkCmdBufClearDepthStencil(cmd, false, 0.0f, uint8_t(stencil >> 16), uint8_t(stencil));
        g_.valido = false;
        if (wfc_frame_capture_.Trace(fotograma_)) {
          REXLOG_INFO("WFC frame {} cleared shadow stencil {}x{}, reference {:02X}, write mask {:02X}",
                      fotograma_, area.width, area.height, stencil & 0xFF, (stencil >> 16) & 0xFF);
        }
      } else if (!paired && con_indices) {
        dkCmdBufDrawIndexed(cmd, primitiva, n_indices, 1, 0, -int32_t(vmin), 0);
      } else if (!paired) {
        dkCmdBufDraw(cmd, primitiva, cuenta, 1, 0, 0);
      }
      if (probe_draw) {
        wfc_frame_probe_.EndDraw(nucleo_);
      }
      if (k + 1 == n_veces && ps && wfc::deko::IsSceneMotionBlurShader(ps->huella) &&
          claves[0] && wfc_frame_capture_.Active(fotograma_)) {
        wfc_motion_draw_frame_ = fotograma_;
      }
      if (wfc_atlas_projection) {
        wfc_shadow_atlas_needs_clear_ = true;
      }
      if (wfc_shadow_mask_init && k + 1 == n_veces) {
        // Run 032 still showed a black 480x288 region with a constant-white fragment export.
        // Fill the entire resolved extent independently of the guest rectangle's rasterization.
        const DkScissor mask_area{0, 0, wfc::deko::kShadowMaskWidth, wfc::deko::kShadowMaskHeight};
        dkCmdBufSetScissors(cmd, 0, &mask_area, 1);
        dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGB, 1.0f, 1.0f, 1.0f, 0.0f);
        g_.valido = false;
        wfc_shadow_mask_initialized_frame_ = fotograma_;
        if (wfc_frame_capture_.Active(fotograma_)) {
          const auto& image = *imagenes_pase_[0];
          wfc_frame_capture_.Record(nucleo_, wfc::deko::FrameCapture::Stage::kLightInitial, image.imagen,
                                    image.formato, mask_area.width, mask_area.height, false);
          REXLOG_INFO("WFC frame {} cleared shadow attenuation RGB across {}x{} before projection",
                      fotograma_, mask_area.width, mask_area.height);
        }
      }
      if (wfc_mask_depth_draw && (control_profundidad & 0x6) == 0x6) {
        wfc_shadow_depth_written_frame_ = fotograma_;
      }
      if (trace_edge) {
        wfc_hdr_edge_trace_.Draw(nucleo_, imagenes_pase_[0]->imagen, p.vs->huella, ps->huella,
                                 control_profundidad, r[kMezcla[0]]);
      }
      if (marcar) {]=]
    "#include <rex/x360/deko/render.h>"
    "#include <rex/x360/deko/render.h>\n#include \"src/deko-color.h\"\n#include \"wfc-rectangle-dksh.h\""
    [=[    if (formato != uint32_t(xenos::ColorRenderTargetFormat::k_8_8_8_8) &&
        formato != uint32_t(xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA)) {]=]
    [=[    if (wfc::deko::ColorTargetFormat(wfc::deko::RenderFormat(formato)) == DkImageFormat_None) {]=]
    [=[    const uint32_t registro = (vs.microcodigo[size_t(elemento.instruccion) * 3] >> 12) & 0x3F;
    const uint32_t original = vs.microcodigo[size_t(elemento.instruccion) * 3 + 1] & 0xFFF;
    size_t q = SIZE_MAX;
    for (const ElementoVertice& otro : vs.elementos) {
      const size_t i = size_t(otro.instruccion) * 3;
      if (((parcheado[i] >> 12) & 0x3F) != registro || (parcheado[i] & 0x1F) != 0) {
        continue;
      }
      if (q == SIZE_MAX) {
        q = i;
      }
      if (MascaraEscrita(parcheado[i + 1] & 0xFFF) == MascaraEscrita(original)) {
        q = i;  // the one that writes the same components
        break;
      }
    }
    if (q == SIZE_MAX) {
      return Rechazar(21, "fetch de vertices no encontrado en el VS parcheado");
    }
    const uint32_t d0 = parcheado[q], d1 = parcheado[q + 1], d2 = parcheado[q + 2];
    const uint32_t ranura = ((d0 >> 20) & 0x1F) * 3 + ((d0 >> 25) & 0x3);
    const uint32_t formato = (d1 >> 16) & 0x3F;
    const uint32_t zancada = (d2 & 0xFF) * 4;]=]
    [=[    // Both exact matches and disc variants preserve instruction offsets.
    // Use the disc swizzle for the compiled input and the live swizzle for the draw.
    const size_t q = size_t(elemento.instruccion) * 3;
    if (q + 2 >= parcheado.size() || (parcheado[q] & 0x1F) != 0) {
      return Rechazar(21, "WFC vertex fetch outside the active microcode");
    }
    const uint32_t d1 = parcheado[q + 1], d2 = parcheado[q + 2];
    const uint32_t original = vs.microcodigo[q + 1] & 0xFFF;
    // A mini-fetch uses the address operands and stride of the previous full fetch.
    size_t full = q;
    if (d1 & (1u << 30)) {
      for (const auto& fetch : vs.elementos) {
        const size_t offset = size_t(fetch.instruccion) * 3;
        if (offset < q && (full == q || offset > full) && !(parcheado[offset + 1] & (1u << 30))) {
          full = offset;
        }
      }
      if (full == q) {
        return Rechazar(25, "WFC mini-fetch has no preceding full fetch");
      }
    }
    const uint32_t address_word = parcheado[full];
    const uint32_t ranura = ((address_word >> 20) & 0x1F) * 3 + ((address_word >> 25) & 0x3);
    const uint32_t formato = (d1 >> 16) & 0x3F;
    const uint32_t zancada = (parcheado[full + 2] & 0xFF) * 4;]=]
    [=[    const int32_t ubicacion = UbicacionDeUso(elemento.uso, elemento.indice_uso);]=]
    [=[    if (elemento.uso & 0x80) {
      // Descriptor layout from ds2-nx via gears2-nx c202b045, SDK patch 0002 (BSD-3-Clause).
      const size_t ordinal = size_t(&elemento - vs.elementos.data());
      if (ordinal >= 32 || offset < 0 || ranura >= 96 || ((address_word >> 25) & 3) == 3) {
        return Rechazar(109, "WFC invalid shader-side vertex descriptor");
      }
      if (((d1 >> 24) & 63) || ((d1 & 0x7000) == 0x5000)) {
        return Rechazar(112, "WFC unsupported shader-side vertex exponent or signed normalization");
      }
      switch (formato) {
        case 6: case 7: case 25: case 26: case 31: case 32:
        case 33: case 34: case 35: case 36: case 37: case 38: case 57:
          break;
        default:
          return Rechazar(300 + formato, "WFC unsupported shader-side vertex format");
      }
      auto& slots = entrada.wfc_manual_slots;
      auto slot = std::find(slots.begin(), slots.end(), ranura);
      const uint32_t binding = uint32_t(slot - slots.begin());
      if (binding >= 4) {
        return Rechazar(110, "WFC shader-side vertex fetch needs more than four buffers");
      }
      if (slot == slots.end()) slots.push_back(ranura);
      entrada.wfc_fetch_descriptors.push_back({uint32_t(ordinal), binding | (formato << 8) |
          (((d1 >> 12) & 3) << 16), uint32_t(offset), zancada, CodigoRemapeo(original, d1 & 0xFFF)});
      continue;
    }
    const int32_t ubicacion = UbicacionDeUso(elemento.uso, elemento.indice_uso);]=]
    [=[  uint32_t bytes_vertices = 0;]=]
    [=[  std::array<Origen, 4> wfc_manual_sources{};
  uint64_t bytes_vertices = 0;
  if (!entrada->wfc_manual_slots.empty()) {
    bytes_vertices += 512 + DK_UNIFORM_BUF_ALIGNMENT;
    for (size_t b = 0; b < entrada->wfc_manual_slots.size(); ++b) {
      const auto* fetch = r + kRegFetch + 2 * entrada->wfc_manual_slots[b];
      const uint32_t address = fetch[0] & 0x1FFFFFFC;
      const uint32_t size = ((fetch[1] >> 2) & 0xFFFFFF) * 4;
      if ((fetch[0] & 3) != uint32_t(xenos::FetchConstantType::kVertex) || !size ||
          uint64_t(address) + size > kMemoriaFisica) {
        return Rechazar(111, "WFC invalid shader-side vertex buffer range");
      }
      wfc_manual_sources[b] = {memoria_->TranslatePhysical(address), static_cast<xenos::Endian>(fetch[1] & 3), size};
      // Load4 reads up to three additional words past the final guest word.
      bytes_vertices += size + 12 + 15;
    }
  }]=]
    "const uint32_t necesarios = bytes_vertices +" "const uint64_t necesarios = bytes_vertices +"
    [=[  std::copy(entrada->remapeos.begin(), entrada->remapeos.end(), compartidas + 74);]=]
    [=[  std::copy(entrada->remapeos.begin(), entrada->remapeos.end(), compartidas + 74);
  compartidas[122] = vmin;  // Reconstruct guest r0.x from SV_VertexID.]=]
    "es_cielo = aplazar_cielo && es_el_domo" "es_cielo = entrada->wfc_manual_slots.empty() && aplazar_cielo && es_el_domo"
    [=[  cortar_etapa(3);]=]
    [=[  if (!entrada->wfc_manual_slots.empty()) {
    for (size_t b = 0; b < entrada->wfc_manual_slots.size(); ++b) {
      const Origen& src = wfc_manual_sources[b];
      const deko::Subida upload = nucleo_.Reservar(src.bytes + 12, 16);
      if (!upload) return Rechazar(13, "WFC shader-side vertex upload exhausted");
      CopiarVertices(TrabajoCopia{src.datos, upload.cpu, src.bytes / 4, src.orden});
      std::memset(static_cast<uint8_t*>(upload.cpu) + src.bytes, 0, 12);
      dkCmdBufBindStorageBuffer(cmd, DkStage_Vertex, uint32_t(b), upload.gpu, src.bytes + 12);
    }
    std::array<std::array<uint32_t, 4>, 32> table{};
    for (const auto& descriptor : entrada->wfc_fetch_descriptors) {
      table[descriptor.ordinal] = {descriptor.format_binding, descriptor.offset, descriptor.stride, descriptor.remap};
    }
    const deko::Subida upload = nucleo_.Reservar(sizeof(table), DK_UNIFORM_BUF_ALIGNMENT);
    if (!upload) return Rechazar(13, "WFC shader-side vertex descriptor upload exhausted");
    std::memcpy(upload.cpu, table.data(), sizeof(table));
    dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 3, upload.gpu, sizeof(table));
  }
  cortar_etapa(3);]=]
    [=[    while (enlace < entrada.enlaces.size() && entrada.enlaces[enlace].ranura != ranura) {]=]
    [=[    while (enlace < entrada.enlaces.size() &&
           (entrada.enlaces[enlace].ranura != ranura || entrada.enlaces[enlace].zancada != zancada)) {]=]
    [=[    } else if (!entrada.enlaces[enlace].zancada) {
      entrada.enlaces[enlace].zancada = zancada;
    }
    DkVtxAttribState& a]=]
    [=[    }
    const uint32_t attribute_words =
        std::bit_width(xenos::GetVertexFormatNeededWords(xenos::VertexFormat(formato), 15));
    auto& stream = entrada.enlaces[enlace];
    stream.min_bytes = std::max(stream.min_bytes, uint32_t(offset) + attribute_words * 4);
    DkVtxAttribState& a]=]
    [=[    if (!entrada.enlaces[b].zancada) {
      return Rechazar(25, "stream de vertices sin zancada");
    }
    entrada.estado_bufers[b] = {entrada.enlaces[b].zancada, 0};]=]
    [=[    entrada.estado_bufers[b] = {entrada.enlaces[b].zancada, 0};]=]
    [=[    uint64_t necesarios = uint64_t(vertices) * enlace.zancada;
    if (inicio + necesarios > disponibles) {
      Avisar(11, "vertices mas alla del final de su bufer: se recorta");
      necesarios = disponibles > inicio ? (disponibles - inicio) / enlace.zancada * enlace.zancada : 0;
    }]=]
    [=[    uint64_t necesarios = enlace.min_bytes;
    if (enlace.zancada) {
      necesarios = uint64_t(vertices) * enlace.zancada;
      if (inicio + necesarios > disponibles) {
        Avisar(11, "vertices mas alla del final de su bufer: se recorta");
        necesarios = disponibles > inicio ? (disponibles - inicio) / enlace.zancada * enlace.zancada : 0;
      }
    } else if (necesarios > disponibles) {
      return Rechazar(25, "WFC constant vertex stream exceeds its fetch range");
    }]=]
    [=[  const uint32_t tipo = iniciador & 0x3F;]=]
    [=[  const uint32_t tipo = iniciador & 0x3F;
  const bool rectangle = tipo == uint32_t(xenos::PrimitiveType::kRectangleList);]=]
    [=[    case 4:
      primitiva = DkPrimitive_Triangles;]=]
    [=[    case 4:
    case uint32_t(xenos::PrimitiveType::kRectangleList):
      primitiva = DkPrimitive_Triangles;]=]
    [=[  if (clase.cielo && mascaras) {]=]
    [=[  if (!rectangle && clase.cielo && mascaras) {]=]
    [=[  const DkShader* vs = ShaderDe(*p.vs, especializacion, ps ? InfoDe(*ps).interpoladores : 0u);]=]
    [=[  if (rectangle && !rectangle_shader_attempted_) {
    rectangle_shader_attempted_ = true;
    rectangle_shader_loaded_ = nucleo_.CargarShader(rectangle_shader_, kWfcRectangleDksh, "WFC rectangle list");
  }
  if (rectangle && !rectangle_shader_loaded_) {
    return Rechazar(108, "WFC rectangle geometry shader unavailable");
  }
  const DkShader* gs = rectangle ? &rectangle_shader_ : nullptr;
  const uint32_t vertex_outputs = rectangle ? ~0u : (ps ? InfoDe(*ps).interpoladores : 0u);
  const DkShader* vs = ShaderDe(*p.vs, especializacion, vertex_outputs);]=]
    [=[  if (vs != g_.vs || fs != g_.ps) {
    const DkShader* shaders[2] = {vs, fs};
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
    g_.vs = vs;
    g_.ps = fs;]=]
    [=[  if (vs != g_.vs || fs != g_.ps || gs != g_.gs) {
    const DkShader* shaders[3] = {vs, fs, gs};
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, gs ? 3 : 2);
    g_.vs = vs;
    g_.ps = fs;
    g_.gs = gs;
    if (gs && !first_rectangle_) {
      first_rectangle_ = true;
      REXLOG_INFO("WFC: rectangle-list shader bound ({} vertices, VS {}, PS {})",
                  cuenta, p.vs->numero, ps ? ps->numero : 0);
    }]=])
wfc_overlay_sdk_file("${REXSDK_DIR}/include/rex/x360/deko/render.h"
    "${wfc_sdk_overlay}/rex/x360/deko/render.h"
    [=[  struct CacheFetch {]=]
    [=[  struct CacheFetch {
    uint64_t wfc_atlas_work = 0;]=]
    "#include <rex/x360/vertices_dedupe.h>"
    "#include <rex/x360/vertices_dedupe.h>\n#include \"src/frame-probe.h\"\n#include \"src/frame-capture.h\""
    [=[  void RampaGamma(const std::array<std::array<uint16_t, 3>, 256>& rampa) override;]=]
    [=[  void RampaGamma(const std::array<std::array<uint16_t, 3>, 256>& rampa) override;
  void WfcBeginOcclusion(uint32_t address);
  bool WfcEndOcclusion(uint32_t address);
  void WfcPollOcclusion(bool submit);
  std::array<uint64_t, 4> WfcOcclusionResults() const { return wfc_occlusion_results_; }]=]
    "uint32_t variante_ps = 0);" "uint32_t variante_ps = 0, uint32_t gamma_mask = 0, uint32_t gamma_high = 0, bool reference = false);"
    "void PrepararDestino(ImagenDk& imagen);"
    "void PrepararDestino(ImagenDk& imagen, bool reverse_depth = false);"
    "ImagenDk* DestinoProfundidad(uint32_t base, uint32_t formato, uint32_t pitch);"
    "ImagenDk* DestinoProfundidad(uint32_t base, uint32_t formato, uint32_t pitch, uint32_t scene_depth_mode);"
    [=[  Resuelta* ObtenerResuelta(uint32_t base, uint32_t ancho, uint32_t alto, uint32_t formato, bool intercambio_rb,
                            bool profundidad);]=]
    [=[  Resuelta* ObtenerResuelta(uint32_t base, uint32_t ancho, uint32_t alto, uint32_t formato, bool intercambio_rb,
                            bool profundidad, bool overwrite_all = false);
  std::array<ImagenDk, 4> wfc_resolve_spares_{};]=]
    [=[  DkMemBlock lectura_bloque_ = nullptr;]=]
    [=[  DkMemBlock lectura_bloque_ = nullptr;
  wfc::deko::FrameProbe wfc_frame_probe_;
  wfc::deko::MenuProbe wfc_menu_probe_;
  wfc::deko::FrameCapture wfc_frame_capture_;
  wfc::deko::HdrEdgeTrace wfc_hdr_edge_trace_;
  // Samples-passed counter pairs are retained until their end work fence completes.
  struct WfcOcclusionQuery { uint64_t work; uint32_t address; };
  static constexpr uint32_t kWfcQueryCapacity = 4096;
  static constexpr uint32_t kWfcQueryReportBytes = 16;
  static constexpr uint32_t kWfcQueryBytes = 2 * kWfcQueryReportBytes;
  DkMemBlock wfc_query_reports_ = nullptr;
  std::array<WfcOcclusionQuery, kWfcQueryCapacity> wfc_queries_{};
  std::unordered_map<uint32_t, uint32_t> wfc_query_destinations_;
  uint32_t wfc_query_head_ = 0;
  uint32_t wfc_query_count_ = 0;
  uint32_t wfc_active_query_address_ = UINT32_MAX;
  uint64_t wfc_query_begin_draw_ = 0;
  uint64_t wfc_work_first_draw_ = 0;
  uint32_t wfc_work_hdr_draws_ = 0;
  uint64_t wfc_last_early_work_ = 0;
  unsigned wfc_early_submits_this_frame_ = 0;
  uint64_t wfc_early_submits_total_ = 0;
  uint64_t wfc_geometry_ns_ = 0, wfc_geometry_peak_ns_ = 0;
  std::array<uint64_t, 4> wfc_occlusion_results_{};
  void WfcCancelOcclusionWrite(uint32_t address);
  void WfcCaptureShaderInputs(const uint32_t* registers, const EntradaShader& shader, uint64_t vs);
  void WfcCaptureLightMask(const uint32_t* registers);
  void WfcBindNeutralLightMask(const uint32_t* registers, const EntradaShader& shader,
                               std::array<DkResHandle, 32>& textures);
  void WfcTraceShadowInputs(const uint32_t* registers);
  void WfcCaptureDepth(const ImagenDk& image, wfc::deko::FrameCapture::Stage stage,
                       uint32_t width, uint32_t height, uint32_t source_width = 0, uint32_t source_height = 0);
  void WfcPopulateShadowDepth(ImagenDk& image);
  void WfcMergeLateSceneDepth();
  void WfcPopulatePostHdrDepth();
  void WfcCapturePresentedFrame(const ImagenDk& image, uint32_t width, uint32_t height);
  void WfcSampleFrame(const char* stage, const ImagenDk& image, uint32_t x, uint32_t y,
                      uint32_t width, uint32_t height);
  std::array<uint64_t, 4> wfc_scene_depth_frames_{UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
  uint64_t wfc_scene_depth_prepass_frame_ = UINT64_MAX;
  uint64_t wfc_scene_depth_merged_frame_ = UINT64_MAX;
  uint64_t wfc_velocity_clear_frame_ = UINT64_MAX;
  uint64_t wfc_motion_draw_frame_ = UINT64_MAX;
  uint64_t wfc_post_hdr_depth_frame_ = UINT64_MAX;
  uint64_t wfc_light_mask_frame_ = UINT64_MAX;
  uint64_t wfc_shadow_inputs_frame_ = UINT64_MAX;
  uint64_t wfc_shadow_depth_frame_ = UINT64_MAX;
  uint64_t wfc_shadow_depth_written_frame_ = UINT64_MAX;
  uint64_t wfc_shadow_mask_initialized_frame_ = UINT64_MAX;
  uint64_t wfc_shadow_atlas_capture_frame_ = UINT64_MAX;
  ImagenDk wfc_depth_preview_;
  bool wfc_reported_dof_resolve_width_ = false;
  bool wfc_reported_neutral_light_mask_ = false;
  bool wfc_reported_late_scene_depth_ = false;
  bool wfc_reported_shadow_depth_ = false;
  bool wfc_reported_shadow_atlas_clear_ = false;
  bool wfc_shadow_atlas_needs_clear_ = true;
  bool wfc_reported_color_exponent_ = false;
  bool wfc_reported_texture_gamma_ = false;
  uint32_t wfc_atlas_upload_logs_ = 0;
  struct WfcGlyphAtlas {
    uint64_t key, address, bytes;
    uint32_t pitch;
    bool tiled;
    uint8_t* staging;
  };
  std::vector<WfcGlyphAtlas> wfc_glyph_atlases_;
  uint32_t wfc_atlas_checks_ = 0, wfc_atlas_changes_ = 0;
  uint32_t wfc_atlas_retries_ = 0, wfc_atlas_misses_ = 0;
  void WfcFinishGlyphAtlases();
  uint64_t wfc_texture_gamma_frame_ = UINT64_MAX;
  std::array<bool, 2> wfc_reported_float_depth_clear_{};]=]
    "static constexpr uint32_t kPalabrasCompartidas = 124;  // 31 float4: what the deko3d library declares"
    "static constexpr uint32_t kPalabrasCompartidas = 128;  // WFC appends per-sampler gamma masks"
    "std::array<uint32_t, 896> sombra_ps_{};   // 224 registers"
    "std::array<uint32_t, 1024> sombra_ps_{};  // 256 registers"
    "    uint32_t zancada = 0;  // bytes"
    "    uint32_t zancada = 0;  // bytes\n    uint32_t min_bytes = 0;  // footprint of a constant vertex stream"
    "  std::vector<Enlace> enlaces;"
    [=[  std::vector<Enlace> enlaces;
  struct WfcFetchDescriptor {
    uint32_t ordinal, format_binding, offset, stride, remap;
  };
  std::vector<WfcFetchDescriptor> wfc_fetch_descriptors;
  std::vector<uint32_t> wfc_manual_slots;]=]
    [=[  bool Copiar3D(const ImagenDk& origen, uint32_t x0, uint32_t y0, uint32_t ancho, uint32_t alto, ImagenDk& destino,
                uint32_t dx, uint32_t dy);]=]
    [=[  bool Copiar3D(const ImagenDk& origen, uint32_t x0, uint32_t y0, uint32_t ancho, uint32_t alto, ImagenDk& destino,
                uint32_t dx, uint32_t dy, int32_t exp_bias = 0, uint32_t source_width = 0,
                uint32_t source_height = 0, bool merge_reverse_depth = false, bool source_7e3 = false);]=]
    [=[  DkShader fs_copia_color_{}, fs_copia_profundidad_{};]=]
    [=[  DkShader fs_copia_color_{}, fs_copia_profundidad_{}, fs_copia_color_tipada_{};
  bool fs_copia_color_tipada_intentada_ = false;
  bool fs_copia_color_tipada_valida_ = false;
  DkShader wfc_shadow_depth_shader_{};
  bool wfc_shadow_depth_shader_attempted_ = false;
  bool wfc_shadow_depth_shader_valid_ = false;
  DkShader rectangle_shader_{};
  bool rectangle_shader_attempted_ = false;
  bool rectangle_shader_loaded_ = false;
  bool first_rectangle_ = false;]=]
    [=[    const DkShader* ps = nullptr;
    DkRasterizerState raster{};]=]
    [=[    const DkShader* ps = nullptr;
    const DkShader* gs = nullptr;
    DkRasterizerState raster{};]=])
include(deko-color.cmake)

# Runs 050, 053 and 069-072 caught sparse writes to a single-level 1024x1024
# k_8 texture. Match its layout, since the guest can relocate the glyph cache.
# Run 098 also shows two alternating sets of linear Bink planes. After a
# static title card each plane can otherwise acquire a different deadline.
# Keep dynamic R8 checks below the sampling and deferral thresholds.
get_filename_component(wfc_textures "${REXSDK_DIR}/src/x360/deko/texturas.cpp" ABSOLUTE)
wfc_overlay_sdk_file("${wfc_textures}" "${wfc_sdk_overlay}/texturas.cpp"
    [=[// ---- The texture of a fetch constant]=]
    [=[// The upload pre-list executes before the draws, even when appended at
// close. Only touch staging owned by this open job. Never roll the ring
// here: that would recursively close the job we are about to submit.
void RenderDk::WfcFinishGlyphAtlases() {
  for (const auto& pending : wfc_glyph_atlases_) {
    auto it = texturas_.find(pending.key);
    if (it == texturas_.end()) continue;
    auto& texture = it->second;
    const auto* raw = memoria_->TranslatePhysical(uint32_t(pending.address));
    uint64_t hash = XXH3_64bits(raw, size_t(pending.bytes));
    bytes_huella_ += pending.bytes;
    ++wfc_atlas_checks_;
    const bool changed = hash != texture.huella_cruda;
    if (wfc_atlas_checks_ == 1 || wfc_atlas_checks_ % 128 == 0) {
      REXLOG_INFO("WFC glyph atlas frame {} work {} checks {} changes {} retries {} misses {}",
                  fotograma_, trabajo_, wfc_atlas_checks_, wfc_atlas_changes_, wfc_atlas_retries_, wfc_atlas_misses_);
    }
    if (!changed) continue;

    constexpr uint32_t side = 1024, size = side * side;
    FormatoDk format;
    temporal_.resize(size);
    if (!FormatoDe(2, format)) continue;
    // Run 099 saw a changing copy, then a short pause and more writes.
    // On changes only, look for two consecutive matching reads. At the
    // limit keep a single verified read rather than delaying new glyphs.
    unsigned stable = 0;
    unsigned reads = 0;
    while (reads < 4 && stable < 2) {
      ++reads;
      if (!LeerNivel(pending.address, pending.tiled, pending.pitch, std::max(pending.pitch, side),
                     format, 0, 0, side, side, side, temporal_.data())) {
        stable = 0;
        break;
      }
      const uint64_t after = XXH3_64bits(raw, size_t(pending.bytes));
      bytes_huella_ += pending.bytes;
      if (hash != after) ++wfc_atlas_retries_;
      stable = hash == after ? stable + 1 : 0;
      hash = after;
    }
    if (wfc_atlas_changes_ + wfc_atlas_misses_ < 32) {
      REXLOG_INFO("WFC glyph update frame {} work {} reads {} stable {} hash {:016X}",
                  fotograma_, trabajo_, reads, stable, hash);
    }
    if (!stable) {
      ++wfc_atlas_misses_;
      continue;
    }
    if (pending.staging) {
      std::memcpy(pending.staging, temporal_.data(), size);
    } else {
      const auto upload = nucleo_.Reservar(size, 256);
      if (!upload) {
        ++wfc_atlas_misses_;
        continue;  // Keep the old hash so the next job retries.
      }
      std::memcpy(upload.cpu, temporal_.data(), size);
      DkImageView view;
      dkImageViewDefaults(&view, &texture.imagen.imagen);
      const DkCopyBuf src{upload.gpu, side, size};
      const DkImageRect rect{0, 0, 0, side, side, 1};
      // Earlier jobs may still sample this image. The end-of-pre-list
      // barrier only orders the new copy against this job's draws.
      DkCmdBuf pre = nucleo_.ComandosPrevios();
      dkCmdBufBarrier(pre, DkBarrier_Full, DkInvalidateFlags_Image);
      dkCmdBufCopyBufferToImage(pre, &src, &view, &rect, 0);
      ++texturas_subidas_;
      bytes_subidos_ += size;
    }
    texture.huella_cruda = hash;
    ++wfc_atlas_changes_;
  }
  wfc_glyph_atlases_.clear();
}

// ---- The texture of a fetch constant]=]
    [=[  TexturaDk& textura = texturas_[clave];]=]
    [=[  const bool wfc_r8 = !cubo && !volumen && formato == 2 && nivel_max == 0;
  const bool wfc_atlas = wfc_r8 && ancho == 1024 && alto == 1024;
  const bool wfc_movie_plane = wfc_r8 && !mosaico &&
      ((ancho == 1280 && alto == 720 && pitch_bloques == 1280) ||
       (ancho == 640 && alto == 360 && pitch_bloques == 768));
  TexturaDk& textura = texturas_[clave];]=]
    [=[  if (textura.fotograma == fotograma_) {]=]
    [=[  uint64_t wfc_atlas_bytes = 0;
  if (wfc_atlas) {
    // Different samplers may name the same image within a job.
    for (const auto& pending : wfc_glyph_atlases_) {
      if (pending.key == clave) return listo();
    }
  } else if (textura.fotograma == fotograma_) {]=]
    [=[  if (textura.con_contenido && fotograma_ < textura.siguiente) {]=]
    [=[  if (!wfc_atlas && textura.con_contenido && fotograma_ < textura.siguiente) {]=]
    [=[    if (dir_base + extension <= kMemoriaFisica) {]=]
    [=[    if (dir_base + extension <= kMemoriaFisica) {
      if (wfc_atlas) {
        // Check a resident atlas once at submission, including jobs with
        // no scene postprocessing. First use still needs an immediate upload.
        if (textura.con_contenido) {
          wfc_glyph_atlases_.push_back({clave, dir_base, extension, pitch_bloques, mosaico, nullptr});
          return listo();
        }
        wfc_atlas_bytes = extension;
      }]=]
    [=[      auto sin_cambios = [&] {
        textura.intervalo = std::min<uint32_t>(textura.intervalo * 2, 32);]=]
    [=[      auto sin_cambios = [&] {
        textura.intervalo = (wfc_atlas || wfc_movie_plane) ? 1u : std::min<uint32_t>(textura.intervalo * 2, 32);]=]
    [=[  textura.con_contenido = true;]=]
    [=[  // Reservar may have switched jobs, so associate the staging pointer only now.
  if (wfc_atlas_bytes) {
    wfc_glyph_atlases_.push_back({clave, dir_base, wfc_atlas_bytes, pitch_bloques, mosaico, subida.cpu});
  }
  if (wfc_atlas && wfc_atlas_upload_logs_ < 12) {
    ++wfc_atlas_upload_logs_;
    REXLOG_INFO("WFC frame {} R8 atlas candidate {:08X} {} swizzle {:03X}", fotograma_, base,
                textura.con_contenido ? "updated" : "created", swizzle);
  }
  textura.con_contenido = true;]=])

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/feed-trace.h" "${wfc_sdk_overlay}/feed-trace.h" COPYONLY)
set(wfc_nucleo "${REXSDK_DIR}/src/ui/deko3d/nucleo.cpp")
wfc_overlay_sdk_file("${wfc_nucleo}" "${wfc_sdk_overlay}/nucleo.cpp"
    [=[#include <rex/ui/deko3d/nucleo.h>]=]
    [=[#include <rex/ui/deko3d/nucleo.h>
#include "feed-trace.h"]=]
    [=[  dkQueueSubmitCommands(cola_, lista);]=]
    [=[  wfc::feed::Mark(wfc::feed::Submit, wfc::feed::closing_work, 1);
  dkQueueSubmitCommands(cola_, lista);]=]
    [=[  dkQueueSubmitCommands(cola_, primera);]=]
    [=[  wfc::feed::Mark(wfc::feed::Submit, wfc::feed::closing_work, 2);
  dkQueueSubmitCommands(cola_, primera);]=]
    [=[  dkQueueFlush(cola_);]=]
    [=[  dkQueueFlush(cola_);
  wfc::feed::Mark(wfc::feed::Flushed, wfc::feed::closing_work);]=])
# Keep the SDK's 128-frame expiration boundaries, but spread reclamation
# across the following frames. Do not retain iterators across insertions.
set(wfc_geometry "${REXSDK_DIR}/src/x360/deko/geometria.cpp")
wfc_overlay_sdk_file("${REXSDK_DIR}/include/rex/x360/deko/geometria.h"
    "${wfc_sdk_overlay}/rex/x360/deko/geometria.h"
    [=[    uint64_t consultas = 0;]=]
    [=[    uint64_t consultas = 0;
    uint64_t wfc_first_seen = 0;]=]
    [=[  std::unordered_map<uint64_t, Entrada> tabla_;]=]
    [=[  std::unordered_map<uint64_t, Entrada> tabla_;
  // An admission hint only. Never use these keys as evidence of matching data.
  static constexpr size_t kWfcRecentRanges = 1u << 14;
  std::vector<uint64_t> wfc_recent_ranges_;]=])
wfc_overlay_sdk_file("${wfc_geometry}" "${wfc_sdk_overlay}/geometria.cpp"
    # Specialize XXH3 for the common 64-byte sample without overreading the tail.
    [=[#include <xxhash.h>]=]
    [=[#define XXH_INLINE_ALL
#include <xxhash.h>]=]
    [=[  return XXH3_64bits(datos + inicio, std::min(kLinea, bytes - inicio));]=]
    [=[  if (bytes - inicio >= kLinea) return XXH3_64bits(datos + inicio, kLinea);
  return XXH3_64bits(datos + inicio, bytes - inicio);]=]
    # Full checks dominate the first 20,000 sampled lookups in the planet menu.
    # Hash contiguous memory once. Build the eight rotating samples only when
    # a range actually enters the store, keeping the SDK's disagreement guard.
    [=[      uint64_t fases[kFases];
      const uint64_t completa = Huellas(datos, bytes, fases);]=]
    [=[      const uint64_t completa = XXH3_64bits(datos, bytes);]=]
    [=[  uint64_t fases[kFases];
  const uint64_t huella = Huellas(datos, bytes, fases);]=]
    [=[  const uint64_t huella = XXH3_64bits(datos, bytes);]=]
    [=[    e.fases_validas = con_fases;
    std::copy(fases, fases + kFases, e.fases);]=]
    [=[    e.fases_validas = false;]=]
    [=[  e.fases_validas = con_fases;
  std::copy(fases, fases + kFases, e.fases);]=]
    [=[  e.fases_validas = false;]=]
    [=[    if (con_fases && !e.fases_validas) {
      e.fases_validas = true;
      std::copy(fases, fases + kFases, e.fases);
    }
    e.cambios = 0;]=]
    [=[    e.cambios = 0;]=]
    [=[    destino = cpu_ + e.offset;]=]
    [=[    if (con_fases && muestreo_) {
      Huellas(datos, bytes, e.fases);
      estadisticas_.bytes_huella += bytes;
      e.fases_validas = true;
    }
    destino = cpu_ + e.offset;]=]
    [=[  tabla_.reserve(1u << 15);]=]
    [=[  tabla_.reserve(1u << 15);
  wfc_recent_ranges_.assign(kWfcRecentRanges, 0);]=]
    [=[    auto [it, insertada] = tabla_.try_emplace(clave);
    encontrada = &it->second;
    nueva = insertada;]=]
    [=[    // The UE3 ring streams many ranges only once. Keep the first use
    // on the upload ring without allocating or hashing a persistent entry.
    // Check the real table first so hint collisions never hide cached blocks.
    auto it = tabla_.find(clave);
    if (it == tabla_.end()) {
      auto& recent = wfc_recent_ranges_[(clave >> 32) & (kWfcRecentRanges - 1)];
      if (recent != clave) {
        recent = clave;
        ++estadisticas_.wfc_first_seen;
        return {};
      }
      it = tabla_.try_emplace(clave).first;
      nueva = true;
    }
    encontrada = &it->second;]=]
    [=[    barrido_ = fotograma_;
    Barrer();]=]
    [=[    barrido_ = fotograma_;
  }
  if (activo() && barrido_ > 256) {
    Barrer();]=]
    [=[Barrer, the only erase,
  // empties this cache.]=]
    [=[Barrer invalidates the slot of each erased node.]=]
    [=[  Entrada& e = *encontrada;]=]
    [=[  Entrada& e = *encontrada;
  // A lookup can arrive before this bucket's turn. Treat an expired
  // first sighting exactly as if the old sweep had already erased it.
  if (!nueva && !e.tam && e.fotograma + 256 < barrido_) {
    e = Entrada{};
    nueva = true;
  }]=]
    [=[  rapida_.fill({});
  // Entries without a block nobody asked for in a while (the first sightings of one-off ranges).
  for (auto it = tabla_.begin(); it != tabla_.end();) {
    if (!it->second.tam && it->second.fotograma + 256 < fotograma_) {
      it = tabla_.erase(it);
    } else {
      ++it;
    }
  }]=]
    [=[  // Rehashing may postpone reclamation, never logical expiration.
  const size_t phase = fotograma_ - barrido_;
  const size_t buckets = tabla_.bucket_count();
  const size_t end = buckets * (phase + 1) / 128;
  for (size_t bucket = buckets * phase / 128; bucket < end; ++bucket) {
    // On MSVC end(bucket) changes when the last node is erased.
    const auto stop = tabla_.end(bucket);
    for (auto it = tabla_.begin(bucket); it != stop;) {
      auto& [key, entry] = *it++;
      if (entry.tam || entry.fotograma + 256 >= barrido_) continue;
      auto& slot = rapida_[key & (kRapidas - 1)];
      if (slot.entrada == &entry) slot = {};
      const uint64_t expired = key;
      tabla_.erase(expired);
    }
  }]=])
get_filename_component(wfc_geometry "${wfc_geometry}" ABSOLUTE)
get_filename_component(wfc_nucleo "${wfc_nucleo}" ABSOLUTE)
get_target_property(wfc_sources wfc SOURCES)
get_filename_component(deko_draws "${deko_draws}" ABSOLUTE)
get_filename_component(deko_targets "${deko_targets}" ABSOLUTE)
list(REMOVE_ITEM wfc_sources "${deko_draws}" "${deko_targets}" "${wfc_nucleo}" "${wfc_geometry}" "${wfc_textures}")
set_property(TARGET wfc PROPERTY SOURCES "${wfc_sources}")
target_sources(wfc PRIVATE "${wfc_sdk_overlay}/nucleo.cpp" "${wfc_sdk_overlay}/dibujos.cpp" "${wfc_sdk_overlay}/destinos.cpp"
                           "${wfc_sdk_overlay}/geometria.cpp" "${wfc_sdk_overlay}/texturas.cpp")
target_include_directories(wfc BEFORE PRIVATE "${wfc_sdk_overlay}")

option(WFC_AUDIO_WAKE "Wake the two WFC audio waits on their buffer event" "$ENV{WFC_AUDIO_WAKE}")
if(WFC_AUDIO_WAKE)
    target_compile_definitions(wfc PRIVATE WFC_AUDIO_WAKE)
    set(sdk_threading "${REXSDK_DIR}/src/core/threading_posix.cpp")
    set(wfc_threading "${wfc_sdk_overlay}/threading_posix.cpp")
    wfc_overlay_sdk_file("${sdk_threading}" "${wfc_threading}"
        "#include <rex/thread.h>"
        [=[#include <rex/thread.h>
extern "C" uint32_t* WfcAudioWakeCounter(size_t count);]=]
        [=[      locks.clear();

      auto now = std::chrono::steady_clock::now();]=]
        [=[      // Only WFC's two audio WaitAny sites put their data event last.
      // Keep that lock until wait_until atomically releases it. Always rescan
      // all objects in order, even after a wake. Stop and reconfiguration
      // events retain the original one millisecond polling limit.
      if (!wait_all && (handles.size() == 2 || handles.size() == 3)) {
        if (auto* wakes = WfcAudioWakeCounter(handles.size())) {
          auto data_lock = std::move(locks.back());
          locks.clear();
          auto start = std::chrono::steady_clock::now();
          if (start >= end_time) {
            return std::make_pair<WaitResult, size_t>(WaitResult::kTimeout, 0);
          }
          auto until = std::min(end_time, start + std::chrono::milliseconds(1));
          if (handles.back()->cond_.wait_until(data_lock, until) == std::cv_status::no_timeout) {
            ++*wakes;
          }
          continue;
        }
      }
      locks.clear();

      auto now = std::chrono::steady_clock::now();]=])
    set_source_files_properties("${sdk_threading}" TARGET_DIRECTORY rexcore PROPERTIES HEADER_FILE_ONLY ON)
    target_sources(rexcore PRIVATE "${wfc_threading}")
    set_property(SOURCE "${wfc_threading}" TARGET_DIRECTORY rexcore PROPERTY INCLUDE_DIRECTORIES
        "${REXSDK_DIR}/src/core")
endif()

# Publish only decoder-owned words when a XMA pass finishes. The WFC mixer
# advances the PCM read cursor in word 9 while the decoder may still be working.
set(sdk_xma_context "${REXSDK_DIR}/src/audio/xma_context.cpp")
set(wfc_xma_context "${wfc_sdk_overlay}/xma_context.cpp")
wfc_overlay_sdk_file("${sdk_xma_context}" "${wfc_xma_context}"
    "#include <algorithm>"
    "#include <algorithm>\n#include <array>\n#include <bit>"
    [=[  fresh.current_buffer = data.current_buffer;
  fresh.output_buffer_read_offset = data.output_buffer_read_offset;

  fresh.Store(context_ptr);]=]
    [=[  fresh.current_buffer = data.current_buffer;

  // Publish decoder progress without storing the guest's PCM read cursor.
  // The write offset and valid bits remain release stores after PCM and decode state.
  auto* destination = reinterpret_cast<uint32_t*>(context_ptr);
  const auto words = std::bit_cast<std::array<uint32_t, 16>>(fresh);
  std::atomic_ref<uint32_t>(destination[2]).store(rex::byte_swap(words[2]), std::memory_order_relaxed);
  std::atomic_ref<uint32_t>(destination[4]).store(rex::byte_swap(words[4]), std::memory_order_relaxed);
  std::atomic_ref<uint32_t>(destination[1]).store(rex::byte_swap(words[1]), std::memory_order_release);
  std::atomic_ref<uint32_t>(destination[0]).store(rex::byte_swap(words[0]), std::memory_order_release);]=])
set_source_files_properties("${sdk_xma_context}" TARGET_DIRECTORY rexaudio PROPERTIES HEADER_FILE_ONLY ON)
target_sources(rexaudio PRIVATE "${wfc_xma_context}")
set_property(SOURCE "${wfc_xma_context}" TARGET_DIRECTORY rexaudio PROPERTY INCLUDE_DIRECTORIES
    "${REXSDK_DIR}/src/audio")

# Identify repeats in host PCM just before it leaves the Switch mixer.
set(sdk_switch_audio "${REXSDK_DIR}/src/audio/switch/switch_audio_system.cpp")
set(wfc_switch_audio "${wfc_sdk_overlay}/switch_audio_system.cpp")
wfc_overlay_sdk_file("${sdk_switch_audio}" "${wfc_switch_audio}"
    "#include <algorithm>"
    "#include <algorithm>\n#include \"src/audio-repeat.h\""
    [=[  std::array<float, kBufferSamples * 2> mix{};]=]
    [=[  std::array<float, kBufferSamples * 2> mix{};
  wfc::AudioRepeatProbe repeats;
  uint32_t repeat_report_buffers = 0;]=]
    [=[    RexSwitchPerfAdd(27, 1);]=]
    [=[    RexSwitchPerfAdd(27, 1);
    static_assert(wfc::AudioRepeatProbe::kStereoSamples == 2 * SwitchAudioDriver::kChannelSamples);
    for (size_t frame = 0; frame < kFramesPerBuffer; ++frame) {
      constexpr size_t stride = wfc::AudioRepeatProbe::kStereoSamples;
      output.repeats.Add(std::span<const int16_t, stride>(samples + frame * stride, stride));
    }
    // 480 successfully submitted buffers are 10.24 seconds of audio at 48 kHz.
    if (++output.repeat_report_buffers == 480) {
      output.repeat_report_buffers = 0;
      const auto stats = output.repeats.TakeStats();
      REXLOG_INFO("WFC audio PCM before audout: {} repeats at 4096 samples ({} strong) in {} audible pairs, "
                  "peak correlation {:.4f}", stats.repeats, stats.strong, stats.compared, stats.peak);
    }]=])
set_source_files_properties("${sdk_switch_audio}" TARGET_DIRECTORY rexaudio PROPERTIES HEADER_FILE_ONLY ON)
target_sources(rexaudio PRIVATE "${wfc_switch_audio}")
set_property(SOURCE "${wfc_switch_audio}" TARGET_DIRECTORY rexaudio PROPERTY INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_SOURCE_DIR};${REXSDK_DIR}/src/audio/switch")

# Poll finished visibility results while the Switch ring sleeps on the write pointer.
wfc_overlay_sdk_file("${REXSDK_DIR}/src/graphics/command_processor.cpp"
    "${wfc_sdk_overlay}/command_processor.cpp"
    [=[#include <algorithm>]=]
    [=[#include <algorithm>
#include "feed-trace.h"]=]
    [=[  write_ptr_index_ = value;]=]
    [=[  wfc::feed::Mark(wfc::feed::Publish, value);
  write_ptr_index_ = value;]=]
    [=[    read_ptr_index_ = ExecutePrimaryBuffer(read_ptr_index_, write_ptr_index);]=]
    [=[    wfc::feed::Mark(wfc::feed::Take, read_ptr_index_, write_ptr_index);
    read_ptr_index_ = ExecutePrimaryBuffer(read_ptr_index_, write_ptr_index);
    wfc::feed::Mark(wfc::feed::Done, read_ptr_index_, write_ptr_index);]=]
    [=[      PrepareForWait();
#if !REX_PLATFORM_SWITCH
      uint32_t loop_count = 0;]=]
    [=[#if !REX_PLATFORM_SWITCH
      PrepareForWait();
      uint32_t loop_count = 0;]=]
    [=[        rex::thread::Wait(write_ptr_index_event_.get(), true, std::chrono::milliseconds(5));
#else]=]
    [=[        PrepareForWait();
        rex::thread::Wait(write_ptr_index_event_.get(), true, std::chrono::milliseconds(5));
#else]=])
get_target_property(wfc_gpu_sources rexgpu-xenos SOURCES)
if(NOT "command_processor.cpp" IN_LIST wfc_gpu_sources)
    message(FATAL_ERROR "The pinned SDK graphics target no longer contains command_processor.cpp")
endif()
list(REMOVE_ITEM wfc_gpu_sources "command_processor.cpp")
set_property(TARGET rexgpu-xenos PROPERTY SOURCES "${wfc_gpu_sources}")
target_sources(rexgpu-xenos PRIVATE "${wfc_sdk_overlay}/command_processor.cpp")

# Physical memory touched by the guest already uses lazy 4 MiB backing chunks.
# Use that granularity for explicit allocations too, while keeping the heap's
# guest-visible sizes and per-page permissions. Limit each new mapping to one
# chunk so the decommit path can still reclaim complete chunks.
set(sdk_guest_memory "${REXSDK_DIR}/src/core/guest_memory_switch.cpp")
set(wfc_guest_memory "${wfc_sdk_overlay}/guest_memory_switch.cpp")
wfc_overlay_sdk_file("${sdk_guest_memory}" "${wfc_guest_memory}"
[=[    const size_t begin = AlignDown(offset, kPageSize);
    const size_t end   = AlignUp(offset + length, kPageSize);

    size_t cur = begin;]=]
[=[    constexpr size_t kPhysicalBase = 0x100000000ull;
    constexpr size_t kPhysicalEnd = 0x120000000ull;
    constexpr size_t kPhysicalChunkSize = 4 * 1024 * 1024;
    const bool physical = offset >= kPhysicalBase && offset < kPhysicalEnd &&
                          length <= kPhysicalEnd - offset;
    const size_t granularity = physical ? kPhysicalChunkSize : kPageSize;
    const size_t begin = AlignDown(offset, granularity);
    const size_t end = AlignUp(offset + length, granularity);

    size_t cur = begin;]=]
    "size_t hueco_fin = end;"
    "size_t hueco_fin = physical ? AlignUp(cur + 1, kPhysicalChunkSize) : end;"
    # libnx takes a guard size, so reserve padding and align the returned address.
    [=[    s.base = static_cast<uint8_t*>(virtmemFindAslr(size, kBlockSize));
    if (s.base) s.reservation = virtmemAddReservation(s.base, size);]=]
    [=[    if (void* window = virtmemFindAslr(size + kBlockSize - kPageSize, kBlockSize)) {
        s.base = reinterpret_cast<uint8_t*>(AlignUp(reinterpret_cast<uintptr_t>(window), kBlockSize));
        s.reservation = virtmemAddReservation(s.base, size);
    }]=]
    [=[        void* shadow = virtmemFindCodeMemory(tam, align);]=]
    [=[        void* shadow = virtmemFindCodeMemory(tam + align - kPageSize, kPageSize);
        if (shadow) shadow = reinterpret_cast<void*>(AlignUp(reinterpret_cast<uintptr_t>(shadow), align));]=])
set_source_files_properties("${sdk_guest_memory}" TARGET_DIRECTORY rexcore PROPERTIES HEADER_FILE_ONLY ON)
target_sources(rexcore PRIVATE "${wfc_guest_memory}")
set_property(SOURCE "${wfc_guest_memory}" TARGET_DIRECTORY rexcore PROPERTY INCLUDE_DIRECTORIES
    "${REXSDK_DIR}/src/core")

# Header enumeration can overlap a checkpoint rewrite. Use the opened stream
# for reads so libnx I/O errors reach the existing enumeration fallback.
set(sdk_content_manager "${REXSDK_DIR}/src/system/xam/content_manager.cpp")
set(wfc_content_manager "${wfc_sdk_overlay}/content_manager.cpp")
wfc_overlay_sdk_file("${sdk_content_manager}" "${wfc_content_manager}"
    [=[#include <array>
#include <cstring>]=]
    [=[#include <array>
#include <cerrno>
#include <cstring>
#include <mutex>]=]
    [=[// A folder name the SD accepts, derived from the one the player sees.]=]
    [=[std::mutex content_header_mutex;

// A folder name the SD accepts, derived from the one the player sees.]=]
    [=[  if (!std::filesystem::exists(header_path)) {
    return;
  }

  auto file = rex::filesystem::OpenFile(header_path, "rb");
  if (!file) {
    return;
  }

  auto file_size = std::filesystem::file_size(header_path);
  if (file_size < sizeof(XCONTENT_AGGREGATE_DATA) + sizeof(license_)) {
    fclose(file);
    return;
  }

  fseek(file, sizeof(XCONTENT_AGGREGATE_DATA), SEEK_SET);
  fread(&license_, 1, sizeof(license_), file);
  fclose(file);]=]
    [=[  const std::lock_guard lock(content_header_mutex);
  auto file = rex::filesystem::OpenFile(header_path, "rb");
  if (!file) {
    return;
  }

  uint32_t license = 0;
  if (fseek(file, sizeof(XCONTENT_AGGREGATE_DATA), SEEK_SET) == 0 &&
      fread(&license, 1, sizeof(license), file) == sizeof(license)) {
    license_ = license;
  }
  fclose(file);]=]
    [=[  auto parent_path = header_path.parent_path();

  if (!std::filesystem::exists(parent_path)) {
    if (!std::filesystem::create_directories(parent_path)) {
      return X_ERROR_ACCESS_DENIED;
    }
  }

  rex::filesystem::CreateEmptyFile(header_path);]=]
    [=[  const std::lock_guard lock(content_header_mutex);
  std::error_code ec;
  std::filesystem::create_directories(header_path.parent_path(), ec);
  if (ec) {
    return X_ERROR_ACCESS_DENIED;
  }]=]
    [=[  fwrite(&data, 1, sizeof(XCONTENT_AGGREGATE_DATA), file);
  if (license_mask != 0) {
    fwrite(&license_mask, 1, sizeof(license_mask), file);
  }
  const bool bien = fclose(file) == 0;]=]
    [=[  const bool header_written = fwrite(&data, 1, sizeof(data), file) == sizeof(data);
  const bool data_written = header_written && (license_mask == 0 ||
      fwrite(&license_mask, 1, sizeof(license_mask), file) == sizeof(license_mask));
  const bool closed = fclose(file) == 0;
  const bool written = data_written && closed;]=]
    [=[              bien ? "escrita" : "FALLO al cerrarse", rex::path_to_utf8(header_path));
  return X_ERROR_SUCCESS;]=]
    [=[              written ? "escrita" : "FALLO al escribir", rex::path_to_utf8(header_path));
  return written ? X_ERROR_SUCCESS : X_ERROR_ACCESS_DENIED;]=]
    [=[  if (!std::filesystem::exists(header_file_path)) {
    return X_ERROR_FILE_NOT_FOUND;
  }

  auto file = rex::filesystem::OpenFile(header_file_path, "rb");
  if (!file) {
    return X_ERROR_FILE_NOT_FOUND;
  }

  auto file_size = std::filesystem::file_size(header_file_path);
  if (file_size < header_size) {
    fclose(file);
    return X_ERROR_FILE_NOT_FOUND;
  }]=]
    [=[  const std::lock_guard lock(content_header_mutex);
  auto file = rex::filesystem::OpenFile(header_file_path, "rb");
  if (!file) {
    const int error = errno;
    if (error != ENOENT) {
      REXSYS_WARN("WFC: could not open save header {} (errno {})",
                  rex::path_to_utf8(header_file_path), error);
    }
    return X_ERROR_FILE_NOT_FOUND;
  }]=])
set_source_files_properties("${sdk_content_manager}" TARGET_DIRECTORY rexruntime PROPERTIES HEADER_FILE_ONLY ON)
target_sources(rexruntime PRIVATE "${wfc_content_manager}")

# The enumeration cache and its readers need the same lock. The driver's
# per-pad lock only protects libnx polling, not the guest slot assignments.
set(sdk_input_system "${REXSDK_DIR}/src/input/input_system.cpp")
set(wfc_input_system "${wfc_sdk_overlay}/input_system.cpp")
wfc_overlay_sdk_file("${sdk_input_system}" "${wfc_input_system}"
    [=[#include <cmath>]=]
    [=[#include <cmath>
#include <mutex>]=]
    [=[constexpr uint32_t kSyntheticOrdinal = UINT32_MAX;]=]
    [=[constexpr uint32_t kSyntheticOrdinal = UINT32_MAX;

std::mutex input_system_mutex;

void TracePrimaryController(uint32_t user_index, const char* query, X_RESULT result,
                            uint32_t& previous) {
  if (user_index == 0 && result != previous) {
    previous = result;
    REXLOG_INFO("WFC: guest controller 1 {} result 0x{:08X}", query, result);
  }
}]=]
    [=[void InputSystem::Shutdown() {]=]
    [=[void InputSystem::Shutdown() {
  const std::lock_guard lock(input_system_mutex);]=]
    [=[                                      X_INPUT_CAPABILITIES* out_caps) {
  SCOPE_profile_cpu_f("hid");]=]
    [=[                                      X_INPUT_CAPABILITIES* out_caps) {
  SCOPE_profile_cpu_f("hid");
  const std::lock_guard lock(input_system_mutex);
  static uint32_t previous = UINT32_MAX;]=]
    [=[  if (ids.empty()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Prefer the pad in hand]=]
    [=[  if (ids.empty()) {
    TracePrimaryController(user_index, "capabilities", X_ERROR_DEVICE_NOT_CONNECTED, previous);
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Prefer the pad in hand]=]
    [=[  auto* driver = DriverForDevice(chosen);
  if (!driver) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  return driver->GetDeviceCapabilities(chosen, flags, out_caps);]=]
    [=[  auto* driver = DriverForDevice(chosen);
  const X_RESULT result = driver ? driver->GetDeviceCapabilities(chosen, flags, out_caps)
                                 : X_ERROR_DEVICE_NOT_CONNECTED;
  TracePrimaryController(user_index, "capabilities", result, previous);
  return result;]=]
    [=[X_RESULT InputSystem::GetState(uint32_t user_index, X_INPUT_STATE* out_state) {
  SCOPE_profile_cpu_f("hid");]=]
    [=[X_RESULT InputSystem::GetState(uint32_t user_index, X_INPUT_STATE* out_state) {
  SCOPE_profile_cpu_f("hid");
  const std::lock_guard lock(input_system_mutex);
  static uint32_t previous = UINT32_MAX;]=]
    [=[  if (!any) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (out_state) {
    *out_state = merged;
  }
  return X_ERROR_SUCCESS;]=]
    [=[  const X_RESULT result = any ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
  TracePrimaryController(user_index, "state", result, previous);
  if (any && out_state) {
    *out_state = merged;
  }
  return result;]=]
    [=[X_RESULT InputSystem::SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) {
  SCOPE_profile_cpu_f("hid");]=]
    [=[X_RESULT InputSystem::SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) {
  SCOPE_profile_cpu_f("hid");
  const std::lock_guard lock(input_system_mutex);]=]
    [=[                                   X_INPUT_KEYSTROKE* out_keystroke) {
  SCOPE_profile_cpu_f("hid");]=]
    [=[                                   X_INPUT_KEYSTROKE* out_keystroke) {
  SCOPE_profile_cpu_f("hid");
  const std::lock_guard lock(input_system_mutex);]=])

set(sdk_switch_input "${REXSDK_DIR}/src/input/switch/switch_input_driver.cpp")
set(wfc_switch_input "${wfc_sdk_overlay}/switch_input_driver.cpp")
wfc_overlay_sdk_file("${sdk_switch_input}" "${wfc_switch_input}"
    [=[  if (connected != slot.connected) {
    slot.connected = connected;]=]
    [=[  if (connected != slot.connected) {
    REXLOG_INFO("WFC: Switch pad slot {} {}, HID style 0x{:08X}, handheld {}",
                index + 1, connected ? "connected" : "disconnected",
                padGetStyleSet(&slot.pad), slot.pad.active_handheld);
    slot.connected = connected;]=])
set_source_files_properties("${sdk_input_system}" "${sdk_switch_input}"
    TARGET_DIRECTORY rexinput PROPERTIES HEADER_FILE_ONLY ON)
target_sources(rexinput PRIVATE "${wfc_input_system}" "${wfc_switch_input}")

if(WFC_ICON AND EXISTS "${WFC_ICON}")
    rexglue_switch_add_nro(wfc NAME "Transformers: War for Cybertron" VERSION "0.1.${WFC_BUILD_ATTEMPT}" ICON "${WFC_ICON}")
else()
    rexglue_switch_add_nro(wfc NAME "Transformers: War for Cybertron" VERSION "0.1.${WFC_BUILD_ATTEMPT}")
endif()
