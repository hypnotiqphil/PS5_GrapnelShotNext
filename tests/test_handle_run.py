"""A texture's handle program answered by the draw path's own evaluator (gpu/vk/handle_run.h) as by the translator's (shader_info.h EvaluateHandleProgram; no game, no GPU).

Two million programs made at random, whole ones, broken ones and such as fill the stack or read slots nothing was kept in: the same answer, and the same words
read in the same order. And the draw path asks that one."""
import argparse
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cxx", "{cxx}"]
TEST = r"""
#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <random>
#include <span>
#include <vector>
#define SHADER_INFO_ONLY 1
@INFO@
#define HANDLE_RUN_TEST 1
@RUN@
int main() {
    std::mt19937_64 r(20261228);
    using Shader::HandleOp;
    const uint32_t ops = (uint32_t)HandleOp::Index + 1;
    uint64_t whole = 0, answers = 0;
    std::vector<uint32_t> code, seen, seen2;
    for (int turn = 0; turn < 2000000; turn++) {
        code.clear();
        const int kind = (int)(r() % 8);
        const auto value = [&]() -> uint32_t { return r() % 4 ? (uint32_t)(r() % 40) : (uint32_t)r(); };
        const auto leaf = [&] {
            switch (r() % 5) {
            case 0: code.insert(code.end(), {(uint32_t)HandleOp::Immediate, value()}); break;
            case 1: code.insert(code.end(), {(uint32_t)HandleOp::Cbuf, (uint32_t)(r() % 18), value()}); break;
            case 2: code.push_back((uint32_t)HandleOp::Index); break;
            case 3: code.insert(code.end(), {(uint32_t)HandleOp::Load, r() % 9 ? (uint32_t)(r() % 6) : value()}); break;
            default: code.insert(code.end(), {(uint32_t)HandleOp::Immediate, value(), (uint32_t)HandleOp::Storage, (uint32_t)(r() % 4)}); break;
            }
        };
        if (kind < 5) {   // (one that a translation could make: leaves put together)
            leaf();
            for (int n = (int)(r() % 12); n > 0; n--) {
                if (r() % 5 == 0) { code.push_back((uint32_t)(r() % 3 ? (r() % 2 ? HandleOp::Neg : HandleOp::Not) : HandleOp::LNot)); continue; }
                if (r() % 6 == 0) { code.insert(code.end(), {(uint32_t)HandleOp::Tee, (uint32_t)(r() % 6)}); continue; }
                if (r() % 9 == 0) { code.insert(code.end(), {(uint32_t)HandleOp::CbufDynamic, (uint32_t)(r() % 18)}); continue; }
                leaf();
                if (r() % 7 == 0) { leaf(); code.push_back((uint32_t)HandleOp::Select); continue; }
                static const HandleOp two[] = {HandleOp::Add, HandleOp::Sub, HandleOp::Mul, HandleOp::And, HandleOp::Or, HandleOp::Xor, HandleOp::Shl, HandleOp::Shr, HandleOp::Sar,
                    HandleOp::UMin, HandleOp::UMax, HandleOp::SMin, HandleOp::SMax, HandleOp::SLt, HandleOp::SLe, HandleOp::SGt, HandleOp::SGe, HandleOp::ULt, HandleOp::ULe,
                    HandleOp::UGt, HandleOp::UGe, HandleOp::Eq, HandleOp::Ne, HandleOp::LAnd, HandleOp::LOr, HandleOp::LXor};
                code.push_back((uint32_t)two[r() % (sizeof two / sizeof *two)]);
            }
        } else if (kind == 5) {   // (more words than the stack holds)
            for (int n = 60 + (int)(r() % 10); n > 0; n--) leaf();
            for (int n = 58 + (int)(r() % 12); n > 0; n--) code.push_back((uint32_t)HandleOp::Add);
        } else {   // (any words at all)
            for (int n = (int)(r() % 24); n > 0; n--) code.push_back(r() % 5 ? (uint32_t)(r() % (ops + 2)) : value());
        }
        const uint32_t element = (uint32_t)(r() % 50);
        const uint64_t salt = r();
        const auto word = [&](uint32_t a, uint32_t b) { return (uint32_t)((a * 0x9E3779B97F4A7C15ull + b + salt) * 0xBF58476D1CE4E5B9ull >> 29); };
        seen.clear(), seen2.clear();
        const auto was = Shader::EvaluateHandleProgram(std::span<const uint32_t>(code), [&](uint32_t i, uint32_t o) { seen.insert(seen.end(), {1, i, o}); return word(i, o); },
                                                       [&](uint32_t i, uint32_t o) { seen.insert(seen.end(), {2, i, o}); return word(i + 100, o); }, element);
        const uint32_t now = handle_run::run(std::span<const uint32_t>(code), [&](uint32_t i, uint32_t o) { seen2.insert(seen2.end(), {1, i, o}); return word(i, o); },
                                             [&](uint32_t i, uint32_t o) { seen2.insert(seen2.end(), {2, i, o}); return word(i + 100, o); }, element);
        whole += was.has_value(), answers += was.value_or(0) != 0;
        if (was.value_or(0) != now || seen != seen2) return std::printf("turn %d: %x and %x, %zu and %zu words read\n", turn, was.value_or(0), now, seen.size() / 3, seen2.size() / 3), 1;
    }
    std::printf("the same for 2000000 programs, %llu of them whole, %llu answers not 0\n", (unsigned long long)whole, (unsigned long long)answers);
    return whole > 900000 && answers > 700000 ? 0 : 1;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    info = (ROOT / "gpu/vk/eden/shader_recompiler/shader_info.h").read_text(encoding="utf-8")
    ops = info[info.index("enum class HandleOp : u32 {"):]
    ops = ops[:ops.index("};") + 2]
    run = info[info.index("template <typename ReadCbuf, typename ReadStorage>\nstd::optional<u32> EvaluateHandleProgram("):]
    run = run[:run.index("\n}\n") + 3]
    ours = (ROOT / "gpu/vk/handle_run.h").read_text(encoding="utf-8")
    ours = re.sub(r"#(pragma once|include .*)", "", ours)
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    code = "\n".join(line.split("//")[0] for line in draw.splitlines())
    assert "handle_run::run(st.info.handle_programs[program]" in code, "the draw path does not ask it"
    assert not re.search(r"\bstage_handle\(s", code), "a draw still asks the translator's evaluator"
    head = "namespace Shader {\nusing u32 = uint32_t;\nusing s32 = int32_t;\n" + ops + "\n" + run + "\n}\n"
    with tempfile.TemporaryDirectory(prefix="handle-run-") as tmp:
        src = Path(tmp) / "t.cpp"
        src.write_text(TEST.replace("@INFO@", head).replace("@RUN@", ours), encoding="utf-8")
        exe = Path(tmp) / "t"
        subprocess.run([shutil.which(args.cxx) or args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout.strip() or r.stderr.strip())
        r.check_returncode()
    print("OK")


if __name__ == "__main__":
    main()
