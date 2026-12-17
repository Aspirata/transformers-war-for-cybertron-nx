"""Precompile exact gamma-mask variants of WFC HDR and menu pixel shaders."""
import argparse
import hashlib
from itertools import product
from pathlib import Path
import re
import tempfile

from wfc_shader_cache import check_dksh, read_pack, run

MODULE_SHA256 = "b60a9cd95a17ab250bf9922610fb6a7cd23882ab0cd59dab8949f393c27feaa8"
MODULE_KEY = 0x742EBFDF74CC0E7C
MATERIAL_SHA256 = "1e7cf92e9652878b80a08ceae11c808a3cfe2db26beee2e72043edf0cad9624d"
MATERIAL_KEY = 0xF55E923E57E5CE04
MASK_LOAD = "floatBitsToUint(g_UboCompartidas.v[31].x)"
HIGH_LOAD = "floatBitsToUint(g_UboCompartidas.v[31].y)"
CAMPAIGN_LOW = 0x77777000
CAMPAIGN_HIGH = 0x7777

# SPIR-V SHA-256 -> (SDK fingerprint, specialization observed in the menu).
# These programs test the shared mask directly, without specialization bit 10.
# Run 103 matched both below. Keep 7D898542763A04EC and 60C86EC32F02D5AF
# dynamic even with zero masks: both darkened the paired GPU samples.
MENU_SHADERS = {
    "377a7ffbd73215e6d83b44b332cadf0bce5ee53559d2dc3d76deaab857d8fbab": (0x47EDB872AB95A093, 0),
    "4764cc0cf5803d775b4c90089b7a776afa90dfcbbd14bcc71d6cf80d20c73e68": (0x087231D16206E0E0, 0),
}

# Run 106 matched the first material. Keep 6A46AACB642DC6C8 dynamic:
# its replay differed in 44,123 pixels despite the expected mask.
PLANET_LOW = 0x77777770
PLANET_SHADERS = {
    "852502a1aafcadef2f15a41560af4eb75910d8cfedc4788cd550ad62bfb7c3e7": (0x65E75EE8C41ECFD9, 7),
}


def zero_gamma_shader(original):
    if original.count(MASK_LOAD) != 1 or original.count("g_UboCompartidas.v[31]") != 1:
        raise ValueError("Unexpected menu gamma mask layout")
    return original.replace(MASK_LOAD, "0u")


def menu_variants(args, modules, *, planet=False):
    shaders = PLANET_SHADERS if planet else MENU_SHADERS
    if not shaders.keys() & modules.keys():
        return []
    name = "Planet" if planet else "Menu"
    parameters = "uint32_t low, uint32_t high" if planet else "uint32_t spec"
    source = [f"#define WFC_HAS_{name.upper()}_GAMMA_PROGRAMS 1",
              f"static std::span<const uint8_t> Wfc{name}GammaProgram(uint64_t hash, {parameters}) {{",
              "  switch (hash) {"]
    with tempfile.TemporaryDirectory() as work:
        spv, frag, dksh = (Path(work) / name for name in ("input.spv", "shader.frag", "shader.dksh"))
        for digest, (key, value) in shaders.items():
            if digest not in modules:
                continue
            spec = 0 if planet else value
            spv.write_bytes(modules[digest])
            if tuple(map(int, run([args.host, "info", spv]).split())) != (key, 0x70002 | spec):
                raise ValueError(f"Unexpected menu fingerprint or specialization mask for {key:016X}")
            run([args.host, "translate", spv, "frag", str(spec), "0", frag])
            original = frag.read_text()
            shader = planet_shader(original, value) if planet else zero_gamma_shader(original)
            lines, size = program_lines(args, frag, dksh, shader)
            reject = f"low != 0x{PLANET_LOW:x}u || high != {value}u" if planet else f"spec != {spec}u"
            source.extend((f"    case 0x{key:016X}ull: {{", f"      if ({reject}) return {{}};"))
            source.extend("      " + line for line in lines)
            source.append("    }")
            print(f"Wfc{name}GammaProgram {key:016X}: {size} bytes")
    source.extend(("    default: return {};", "  }", "}"))
    return source


def fold_slots(original, low, slots):
    match = re.search(r"\buint (\w+) = " + re.escape(MASK_LOAD) + ";", original)
    if not match or original.count(MASK_LOAD) != 1:
        raise ValueError("Unexpected low gamma mask load")
    word = match.group(1)
    result = original
    for slot in slots:
        operand = f"({word} >> {4 * slot}u)" if slot else word
        pattern = r"(?<!\w)" + re.escape(operand + " & 15u") + r"(?=;)"
        value = (low >> (4 * slot)) & 15
        result, count = re.subn(pattern, f"{value}u", result)
        if count != 1:
            raise ValueError(f"Unexpected gamma extraction for slot {slot}")
    return result


def planet_shader(original, high):
    # Keep slots 7 and 8 dynamic. Full folding raised register use from 72 to 90.
    if original.count(HIGH_LOAD) != bool(high) or original.count("g_UboCompartidas.v[31]") != 1 + bool(high):
        raise ValueError("Unexpected planet gamma mask layout")
    return fold_slots(original, PLANET_LOW, range(7))


def campaign_shader(original):
    # Leave slots 5 and 6 dynamic. Folding those too raised UAM's register count from 61 to 77.
    if original.count(HIGH_LOAD) != 1:
        raise ValueError("Unexpected campaign gamma mask loads")
    return fold_slots(original.replace(HIGH_LOAD, f"0x{CAMPAIGN_HIGH:x}u"), CAMPAIGN_LOW, (0, 1, 2, 3, 4, 7))


def program_lines(args, frag, dksh, shader):
    frag.write_text(shader, encoding="ascii")
    run([args.uam, "-s", "frag", "-o", dksh, frag])
    data = dksh.read_bytes()
    check_dksh(data, "frag")
    lines = ["static constexpr uint8_t program[] = {"]
    for offset in range(0, len(data), 24):
        lines.append("  " + ",".join(map(str, data[offset:offset+24])) + ",")
    lines.extend(("};", "return program;"))
    return lines, len(data)


def variants(args, module, expected_key, name, mask_load, word_count):
    source = [f"static std::span<const uint8_t> {name}(uint32_t mask) {{", "  switch (mask) {"]
    sizes = []
    with tempfile.TemporaryDirectory() as work:
        spv, frag, dksh = (Path(work) / name for name in ("input.spv", "shader.frag", "shader.dksh"))
        spv.write_bytes(module)
        key, spec_mask = map(int, run([args.host, "info", spv]).split())
        if key != expected_key or spec_mask != 0x70402:
            raise ValueError("Unexpected SDK fingerprint or specialization mask")
        run([args.host, "translate", spv, "frag", "1024", "0", frag])
        original = frag.read_text()
        if original.count(mask_load) != 1 or original.count("g_UboCompartidas.v[31]") != word_count:
            raise ValueError("Unexpected gamma mask layout")
        for channels in product((0, 7, 15), repeat=4):
            mask = sum(channel << (4 * slot) for slot, channel in enumerate(channels))
            if not mask and word_count == 1:
                continue
            lines, size = program_lines(args, frag, dksh, original.replace(mask_load, f"0x{mask:x}u"))
            sizes.append(size)
            source.append(f"    case 0x{mask:x}: {{")
            source.extend("      " + line for line in lines)
            source.append("    }")
        source.extend(("    default: return {};", "  }", "}"))
        if expected_key == MATERIAL_KEY:
            lines, size = program_lines(args, frag, dksh, campaign_shader(original))
            source.extend(("#define WFC_HAS_CAMPAIGN_GAMMA_PROGRAM 1",
                           "static std::span<const uint8_t> WfcCampaignGammaProgram(uint32_t low, uint32_t high) {",
                           f"  if (low != 0x{CAMPAIGN_LOW:x}u || high != 0x{CAMPAIGN_HIGH:x}u) return {{}};"))
            source.extend("  " + line for line in lines)
            source.append("}")
            print(f"WfcCampaignGammaProgram: {size} bytes")
    print(f"{name}: {len(sizes)} variants, {min(sizes)} to {max(sizes)} bytes per DKSH")
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("pack", "host", "uam", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--menu-pack", type=Path, help="Optional WFCS pack with captured menu shaders")
    args = parser.parse_args()
    wanted = {MODULE_SHA256, MATERIAL_SHA256}
    modules = {}
    for stage, code in read_pack(args.pack):
        if stage == "frag":
            digest = hashlib.sha256(code).hexdigest()
            if digest in wanted:
                modules[digest] = code
    if MODULE_SHA256 not in modules:
        parser.error("The pack does not contain the supported intro SPIR-V module")
    if args.menu_pack:
        supported = MENU_SHADERS.keys() | PLANET_SHADERS.keys()
        for stage, code in read_pack(args.menu_pack):
            if stage == "frag":
                digest = hashlib.sha256(code).hexdigest()
                if digest in supported:
                    modules[digest] = code
        if not supported & modules.keys():
            parser.error("The menu pack does not contain any supported menu SPIR-V modules")
    source = variants(args, modules[MODULE_SHA256], MODULE_KEY, "WfcGammaProgram", MASK_LOAD, 1)
    if MATERIAL_SHA256 in modules:
        material = variants(args, modules[MATERIAL_SHA256], MATERIAL_KEY, "WfcMaterialGammaProgram", HIGH_LOAD, 2)
        source = ["#define WFC_HAS_MATERIAL_GAMMA_PROGRAMS 1", *source, *material]
    if args.menu_pack:
        source.extend(menu_variants(args, modules))
        source.extend(menu_variants(args, modules, planet=True))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("\n".join(source) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
