#include <rex/ui/deko3d/cache_dksh.h>
#include <rex/ui/deko3d/glsl.h>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include "shader-transforms.h"

using namespace rex::deko3d;

int main(int argc, char** argv) {
  try {
    if (argc < 3) return 2;
    std::ifstream input(argv[2], std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open input");
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
    if (std::string(argv[1]) == "observed") {
      CacheDksh cache;
      std::string error;
      if (!cache.Cargar(bytes, error)) throw std::runtime_error(error);
      for (const auto& [key, binary] : cache.entradas())
        std::cout << key.huella << ' ' << key.especializacion << ' ' << key.variante << '\n';
      return 0;
    }
    if (bytes.size() < 20 || bytes.size() % 4) throw std::runtime_error("Invalid SPIR-V size");
    std::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), bytes.size());
    if (words[0] != 0x07230203) throw std::runtime_error("Invalid SPIR-V magic");
    if (std::string(argv[1]) == "ps-inputs") {
      const auto shader = SpirvAGlsl(words, 0);
      if (shader.vertices || shader.glsl.empty()) throw std::runtime_error("Invalid pixel shader: " + shader.error);
      std::cout << HuellaSpirv(words) << ' ' << shader.interpoladores << '\n';
      return 0;
    }
    if (std::string(argv[1]) == "info") {
      std::cout << HuellaSpirv(words) << ' ' << MascaraEspecializacion(words) << '\n';
      return 0;
    }
    if (argc != 7 || std::string(argv[1]) != "translate") return 2;
    const bool vertex = std::string(argv[3]) == "vert";
    const uint32_t spec = std::stoul(argv[4]), variant = std::stoul(argv[5]);
    auto shader = SpirvAGlsl(words, spec, vertex ? variant : UINT32_MAX);
    if (shader.glsl.empty() || shader.vertices != vertex) throw std::runtime_error("Shader translation failed: " + shader.error);
    if (!vertex) {
      if (variant & 0xfeu) throw std::runtime_error("Unknown replacement shader variant");
      if (variant & 1u) DeclararZTemprana(shader.glsl);
      ApplyColorExponents(shader.glsl, variant);
    }
    std::ofstream output(argv[6], std::ios::binary);
    output << shader.glsl;
    output.close();
    if (!output) throw std::runtime_error("Failed to write shader");
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
