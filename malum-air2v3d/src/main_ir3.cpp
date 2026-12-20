/* air2ir3: compile one Metal AIR entry point to Adreno A690 (FD690) ISA through Mesa ir3, offline.
 * Writes <out>/<entry>.<stage>.ir3 (raw ISA), .json (layout for the command-stream emitter, format 1) and
 * .dis (ir3's disassembly). Design: docs/superpowers/specs/2026-12-20-q8b-air-ir3-offline-compiler-design.md */
#include "air_module.hpp"
#include "air_to_nir.hpp"
#include "fc_arg.hpp"
#include "ir3_backend.hpp"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#ifndef AIR2IR3_MESA_PIN
#define AIR2IR3_MESA_PIN "unknown"
#endif

namespace {

using air2v3d::Ir3Io;
using air2v3d::Ir3Program;

const char *stage_tag(Air2V3DStage s) {
    switch (s) {
    case AIR2V3D_STAGE_VERTEX:
        return "vs";
    case AIR2V3D_STAGE_FRAGMENT:
        return "fs";
    default:
        return "cs";
    }
}

std::string json_str(const std::string &s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            o += '\\';
            o += static_cast<char>(c);
        } else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof(b), "\\u%04x", c);
            o += b;
        } else {
            o += static_cast<char>(c);
        }
    }
    return o + "\"";
}

template <typename T, typename F> std::string json_list(const std::vector<T> &v, F f) {
    std::string o = "[";
    for (size_t i = 0; i < v.size(); ++i) o += (i ? ", " : "") + f(v[i]);
    return o + "]";
}

std::string io_json(const Ir3Io &io) {
    std::ostringstream s;
    s << std::boolalpha << "{\"slot\": " << unsigned(io.slot) << ", \"regid\": " << unsigned(io.regid)
      << ", \"compmask\": " << unsigned(io.compmask) << ", \"inloc\": " << unsigned(io.inloc)
      << ", \"sysval\": " << io.sysval << ", \"bary\": " << io.bary << ", \"flat\": " << io.flat
      << ", \"half\": " << io.half << "}";
    return s.str();
}

std::string program_json(const Ir3Program &p) {
    std::ostringstream s;
    s << "{\n  \"format\": 1,\n  \"mesa\": " << json_str(AIR2IR3_MESA_PIN) << ",\n  \"device\": \"FD690\",\n"
      << "  \"entry\": " << json_str(p.entry_name) << ",\n  \"stage\": \"" << stage_tag(p.stage) << "\",\n"
      << "  \"sizedwords\": " << p.bin.size() << ",\n  \"constant_data_offset\": " << p.constant_data_offset
      << ",\n  \"instrlen\": " << p.instrlen << ",\n  \"constlen\": "
      << p.constlen << ",\n  \"branchstack\": " << p.branchstack << ",\n  \"max_reg\": " << p.max_reg
      << ",\n  \"max_half_reg\": " << p.max_half_reg << ",\n  \"double_threadsize\": "
      << (p.double_threadsize ? "true" : "false") << ",\n  \"mergedregs\": " << (p.mergedregs ? "true" : "false")
      << ",\n  \"pvtmem_size\": " << p.pvtmem_size << ",\n  \"shared_size\": " << p.shared_size
      << ",\n  \"local_size\": [" << p.local_size[0] << ", " << p.local_size[1] << ", " << p.local_size[2]
      << "],\n  \"num_ubos\": " << p.num_ubos << ",\n  \"const_allocs\": "
      << json_list(p.const_allocs,
                   [](const air2v3d::Ir3ConstAlloc &a) {
                       return "{\"type\": " + std::to_string(a.type) + ", \"offset_vec4\": " +
                              std::to_string(a.offset_vec4) + ", \"size_vec4\": " + std::to_string(a.size_vec4) + "}";
                   })
      << ",\n  \"ubo_ranges\": "
      << json_list(p.ubo_ranges,
                   [](const air2v3d::Ir3UboRange &r) {
                       return "{\"block\": " + std::to_string(r.block) + ", \"offset\": " + std::to_string(r.offset) +
                              ", \"start\": " + std::to_string(r.start) + ", \"end\": " + std::to_string(r.end) + "}";
                   })
      << ",\n  \"immediates_offset_vec4\": " << p.immediates_offset_vec4 << ",\n  \"immediates\": "
      << json_list(p.immediates, [](uint32_t v) { return std::to_string(v); })
      << ",\n  \"constant_data\": "
      << json_list(p.constant_data, [](uint8_t v) { return std::to_string(v); })
      << ",\n  \"inputs\": " << json_list(p.inputs, io_json) << ",\n  \"outputs\": " << json_list(p.outputs, io_json)
      << ",\n  \"bindings\": "
      << json_list(p.bindings,
                   [](const Air2V3DBinding &b) {
                       return "{\"kind\": " + std::to_string(b.kind) + ", \"metal_index\": " +
                              std::to_string(b.metal_index) + ", \"slot\": " + std::to_string(b.v3d_slot) +
                              ", \"components\": " + std::to_string(b.components) + ", \"name\": " +
                              json_str(b.name) + "}";
                   })
      << ",\n  \"stats\": {\"instrs\": " << p.stats.instrs << ", \"preamble_instrs\": " << p.stats.preamble_instrs
      << ", \"nops\": " << p.stats.nops << ", \"movs\": " << p.stats.movs << ", \"covs\": " << p.stats.covs
      << ", \"loops\": " << p.stats.loops << ", \"ss\": " << p.stats.ss << ", \"sy\": " << p.stats.sy
      << ", \"sstall\": " << p.stats.sstall << ", \"systall\": " << p.stats.systall
      << ", \"max_waves\": " << p.stats.max_waves << "}\n}\n";
    return s.str();
}

bool write_file(const std::string &path, const void *data, size_t n) {
    std::ofstream f(path, std::ios::binary);
    f.write(static_cast<const char *>(data), static_cast<std::streamsize>(n));
    return static_cast<bool>(f);
}

/* air2v3d_default_options()/air2v3d_status_string() live with the V3D context in air2v3d_api.cpp */
Air2V3DCompileOptions default_options() {
    Air2V3DCompileOptions o{};
    o.stage = AIR2V3D_STAGE_AUTO;
    o.workgroup_size[0] = 16;
    o.workgroup_size[1] = 1;
    o.workgroup_size[2] = 1;
    o.color_rt_mask = 0x1u;
    o.emit_disassembly = true;
    return o;
}

const char *status_name(Air2V3DStatus st) {
    switch (st) {
    case AIR2V3D_OK:
        return "OK";
    case AIR2V3D_ERR_INVALID_ARG:
        return "INVALID_ARG";
    case AIR2V3D_ERR_PARSE_FAILED:
        return "PARSE_FAILED";
    case AIR2V3D_ERR_ENTRY_NOT_FOUND:
        return "ENTRY_NOT_FOUND";
    case AIR2V3D_ERR_UNSUPPORTED_IR:
        return "UNSUPPORTED_IR";
    case AIR2V3D_ERR_NIR_VALIDATION:
        return "NIR_VALIDATION";
    case AIR2V3D_ERR_V3D_COMPILE:
        return "BACKEND_COMPILE";
    case AIR2V3D_ERR_OUT_OF_MEMORY:
        return "OUT_OF_MEMORY";
    }
    return "UNKNOWN";
}

/* The entry name comes from the input file: it becomes a file name only if it cannot leave out_dir. */
bool safe_file_name(const std::string &n) {
    if (n.empty() || n[0] == '.' || n.size() > 200) return false;
    for (unsigned char c : n)
        if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    return true;
}

int usage(const char *argv0) {
    std::cerr << "Usage: " << argv0 << " <input.metallib|.air|.ll> --entry <name> --out-dir <dir> [--fc N=true|false|INT|FLOAT]... [--dump-nir]\n";
    return 1;
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) return usage(argv[0]);
    std::string out_dir;
    Air2V3DCompileOptions opts = default_options();
    air2v3d::FcArgs fcs;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--entry" && i + 1 < argc)
            opts.entry_name = argv[++i];
        else if (a == "--out-dir" && i + 1 < argc)
            out_dir = argv[++i];
        else if (a == "--fc" && i + 1 < argc) {
            if (!fcs.add(argv[++i])) return usage(argv[0]);
        } else if (a == "--dump-nir")
            opts.emit_nir_text = true;
        else
            return usage(argv[0]);
    }
    if (out_dir.empty()) return usage(argv[0]);
    fcs.apply(opts);

    std::ifstream ifs(argv[1], std::ios::binary);
    if (!ifs) {
        std::cerr << "Error: cannot open " << argv[1] << "\n";
        return 1;
    }
    std::vector<char> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());

    air2v3d::Ir3Backend backend;
    if (!backend.valid()) {
        std::cerr << "Error: Mesa has no FD690 entry or ir3_compiler_create failed\n";
        return 1;
    }
    std::string err;
    air2v3d::ParsedAirModule parsed;
    Air2V3DStatus st = air2v3d::parse_air_module(bytes.data(), bytes.size(), opts.entry_name, parsed, err);
    const air2v3d::AirEntryPoint *entry =
        st == AIR2V3D_OK ? air2v3d::select_entry_point(parsed, opts.stage, opts.entry_name) : nullptr;
    if (st == AIR2V3D_OK && !entry) {
        st = AIR2V3D_ERR_ENTRY_NOT_FOUND;
        err = "No matching Metal AIR entry point found in module";
    }
    air2v3d::TranslatedNir translated;
    if (st == AIR2V3D_OK) {
        air2v3d::specialize_air_module(*parsed.module, *entry->function, opts);
        st = air2v3d::translate_air_to_nir(*entry, opts, backend.nir_options(), translated, err);
    }
    Ir3Program prog;
    if (st == AIR2V3D_OK) st = backend.compile(*entry, translated, opts, prog, err);
    if (st != AIR2V3D_OK) {
        std::cerr << "Compile failed [" << status_name(st) << "]: " << err << "\n";
        return 2;
    }

    if (!safe_file_name(prog.entry_name)) {
        std::cerr << "Error: entry name is not a safe file name (allowed: A-Z a-z 0-9 _ - ., no leading .)\n";
        return 1;
    }
    const std::string base = out_dir + "/" + prog.entry_name + "." + stage_tag(prog.stage);
    const std::string json = program_json(prog);
    if (!write_file(base + ".ir3", prog.bin.data(), prog.bin.size() * 4) ||
        !write_file(base + ".json", json.data(), json.size()) ||
        !write_file(base + ".dis", prog.disassembly.data(), prog.disassembly.size())) {
        std::cerr << "Error: cannot write " << base << ".*\n";
        return 1;
    }
    if (!prog.nir_text.empty()) std::cout << prog.nir_text << "\n";
    std::cout << "[air2ir3] " << prog.entry_name << " (" << stage_tag(prog.stage) << ") -> FD690: "
              << prog.stats.instrs << " instrs, " << prog.bin.size() * 4 << " bytes, max_reg " << prog.max_reg
              << ", constlen " << prog.constlen << ", " << prog.bindings.size() << " bindings\n";
    return 0;
}
