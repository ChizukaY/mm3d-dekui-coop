// SPDX-License-Identifier: GPL-2.0-or-later
// Research aid: disassembles a game code dump (DEKUI_CODE_DUMP, base 0x100000).
//   code_disasm <dump> list <addr> <count>     ARM disassembly
//   code_disasm <dump> callers <addr>          BL/B/BLX immediates reaching addr
//   code_disasm <dump> words <value>           words equal to value (pointers, literals)
//   code_disasm <dump> start <addr>            nearest preceding PUSH {...,lr}
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <dynarmic/interface/A32/disassembler.h>

using U32 = std::uint32_t;
static constexpr U32 Base = 0x100000;

int main(int argc, char** argv) {
    if (argc < 4) {
        std::puts("usage: code_disasm <dump> list|callers|words|start <addr> [count]");
        return 2;
    }
    std::FILE* f = std::fopen(argv[1], "rb");
    if (!f) return 1;
    std::vector<U32> code(0x200000);
    code.resize(std::fread(code.data(), 4, code.size(), f));
    std::fclose(f);
    const std::string mode = argv[2];
    const U32 addr = static_cast<U32>(std::strtoul(argv[3], nullptr, 0));
    const auto word = [&](U32 a) -> U32 {
        const U32 i = (a - Base) / 4;
        return a >= Base && i < code.size() ? code[i] : 0;
    };
    if (mode == "list") {
        const U32 count = argc > 4 ? static_cast<U32>(std::strtoul(argv[4], nullptr, 0)) : 32;
        for (U32 i = 0; i < count; ++i) {
            const U32 a = addr + i * 4, w = word(a);
            std::printf("%08X  %08X  %s\n", a, w, Dynarmic::A32::DisassembleArm(w).c_str());
        }
    } else if (mode == "callers") {
        for (U32 i = 0; i < code.size(); ++i) {
            const U32 a = Base + i * 4, w = code[i];
            if (((w >> 25) & 7) != 5) continue; // B/BL (and BLX imm with cond 0xF)
            std::int32_t off = static_cast<std::int32_t>(w << 8) >> 6;
            U32 target = a + 8 + off;
            if ((w >> 28) == 0xf) target |= 0; // BLX to Thumb: not used by this game
            if (target == addr) std::printf("%08X  %08X  %s\n", a, w, Dynarmic::A32::DisassembleArm(w).c_str());
        }
    } else if (mode == "words") {
        for (U32 i = 0; i < code.size(); ++i)
            if (code[i] == addr) std::printf("%08X\n", Base + i * 4);
    } else if (mode == "ldst") {
        // LDR/STR (word, immediate offset) with this offset: argv[3] offset, argv[4] "ld" or "st".
        const bool load = argc > 4 && std::string(argv[4]) == "ld";
        for (U32 i = 0; i < code.size(); ++i) {
            const U32 w = code[i];
            if ((w >> 28) == 0xf || (w & 0x0e500000) != 0x04000000 || ((w >> 20) & 1) != (load ? 1u : 0u)) continue;
            if ((w & 0xfff) != addr || !((w >> 23) & 1)) continue;
            std::printf("%08X  %08X  %s\n", Base + i * 4, w, Dynarmic::A32::DisassembleArm(w).c_str());
        }
    } else if (mode == "grep") {
        // argv[3]: text to find in the disassembly; argv[4]: lines of context before.
        const std::string needle = argv[3];
        const U32 before = argc > 4 ? static_cast<U32>(std::strtoul(argv[4], nullptr, 0)) : 0;
        for (U32 i = 0; i < code.size(); ++i) {
            if (Dynarmic::A32::DisassembleArm(code[i]).find(needle) == std::string::npos) continue;
            for (U32 j = i >= before ? i - before : 0; j <= i; ++j)
                std::printf("%08X  %08X  %s\n", Base + j * 4, code[j], Dynarmic::A32::DisassembleArm(code[j]).c_str());
            if (before) std::puts("--");
        }
    } else if (mode == "start") {
        for (U32 a = addr; a >= Base && addr - a < 0x4000; a -= 4) {
            const U32 w = word(a);
            if ((w & 0xffff4000) == 0xe92d4000) { // STMDB sp!, {..., lr}
                std::printf("%08X  %08X  %s\n", a, w, Dynarmic::A32::DisassembleArm(w).c_str());
                break;
            }
        }
    }
    return 0;
}
