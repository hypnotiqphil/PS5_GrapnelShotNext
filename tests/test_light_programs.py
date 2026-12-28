"""The kept programs without their code (gpu/vk/light_programs.h, vk_progcache.cpp): the file, and who asks it.

The PS5's disk gives a title about 90 MB a second, and a save's loading read 995 MB of programs, nearly all of it code that nobody
looks at: the driver's cache has the pipelines, by the modules' identifiers. About 100 programs were still unread at the first picture,
and the thread drawing it read them itself: 0.7 to 1.4 s of a freeze (28/12/2026).

1. The file (light_programs_test.cpp, the real header with the renderer's own zstd): what a PC writes is read back byte for byte, by
   several threads at once; another program cache's, another driver's, a cut or damaged one is refused whole; a damaged record alone
   does not read, and no other is lost with it.
2. The source: a record is asked for there first by both reads of the program cache, and read whole when it is not there or does not
   read; the file is opened before the records are listed; a preparation for the console makes it, and only such a one.
The stand-ins its programs have for modules: tests/test_lazy_modules.py. That each program is the one its whole record gives:
RX_VK_LIGHT_VERIFY=1, in the game. No game or GPU is needed.

python -I -B tests/test_light_programs.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def check_source():
    cache = (ROOT / "gpu/vk/vk_progcache.cpp").read_text(encoding="utf-8")
    main = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    whole, light = block(cache, "void program_cache_read(FILE* in"), block(cache, "program_cache_read_light(FILE* in")
    need(0 < whole.index("program_from_light(key, d)") < whole.index("fread("), "a record is read whole before the small file is asked")
    need(0 < light.index("program_from_light(key, d)") < light.index("fread("), "a compute record is read before the small file is asked")
    opened = between(cache, "light_open(path, stamp, order);", "disk_records[key].push_back(d);")
    need(opened.count(";") <= 2, "the records are listed before the small file has told them their numbers")
    asked = block(cache, "std::unique_ptr<Program> program_from_light(")
    for part in ("!light || !d.light", "lazy_ready.load(", "driver_faulted_program(key)", "answers_fit(", "(uint64_t)d.at"):
        need(part in asked, "program_from_light does not look at " + part)
    need("p.stages[0].packed->far_at) return 0;" in block(cache, "size_t program_cache_drop_loaded("),
         "a program without its code is let go as if it had some: its next pipeline would read it")
    made = main.index("program_cache_light_make(")
    need(main.count("program_cache_light_make(") == 1 and 'getenv("RX_VK_CONSOLE_PREPARE_RUN")' in main[made - 400:made] and
         main.rindex("if (prepare_only()) {", 0, made) > 0, "the small file is made elsewhere than in a preparation for the console")
    need("program_cache_identifiers_on();" in block((ROOT / "gpu/vk/vk_programs.cpp").read_text(encoding="utf-8"), "void module_ids_on()"),
         "the program cache is not told that the driver's modules have identifiers")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="g++")
    args = ap.parse_args()
    check_source()
    zbic = ROOT / "third_party/zbic"
    with tempfile.TemporaryDirectory(prefix="light-programs-") as tmp:
        folder = Path(tmp).resolve()
        exe, zstd = folder / "light.exe", folder / "zstd.o"
        c = subprocess.Popen([args.cxx, "-x", "c", "-O2", "-I" + str(zbic), "-c", str(zbic / "zstd.c"), "-o", str(zstd)], cwd=folder)
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(zbic),
                        "-c", str(ROOT / "tests/light_programs_test.cpp"), "-o", str(folder / "light.o")], check=True, cwd=folder)
        need(c.wait() == 0, "zstd did not compile")
        subprocess.run([args.cxx, "-pthread", str(folder / "light.o"), str(zstd), "-o", str(exe)], check=True, cwd=folder)
        ran = subprocess.run([str(exe), str(folder)], capture_output=True, text=True, timeout=100)
        need(ran.returncode == 0 and ran.stdout.startswith("ok"), "the file's checks:\n" + ran.stdout + ran.stderr)
        print("PASS: programs without their code: " + ran.stdout.strip())


if __name__ == "__main__":
    main()
