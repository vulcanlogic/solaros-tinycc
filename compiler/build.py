#!/usr/bin/env python3
"""Prepare the pinned TinyCC checkout with the SolarOS target backends."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import urllib.request
import fcntl

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
ROOT = Path(os.environ.get("SOLAROS_FIRMWARE_PROJECT_DIR", REPO.parent / "solar_os")).resolve()
CACHE = REPO / ".pio/tinycc"
_source_lock = None


def run(*args, cwd=None):
    subprocess.run([str(a) for a in args], cwd=cwd, check=True, timeout=120)


def replace(path, old, new):
    text = path.read_text()
    if text.count(old) != 1:
        raise RuntimeError(f"upstream patch context changed: {path.name}: {old[:60]}")
    path.write_text(text.replace(old, new))


def prepare(archive=None, target="xtensa"):
    global _source_lock
    pin = json.loads((HERE / "upstream.json").read_text())
    CACHE.mkdir(parents=True, exist_ok=True)
    # Independent package builds share generated sources and compiler outputs.
    # Keep ownership until process exit, including compilation after prepare.
    if _source_lock is None:
        _source_lock = (CACHE / "source.lock").open("a+")
        fcntl.flock(_source_lock.fileno(), fcntl.LOCK_EX)
    archive = Path(archive) if archive else CACHE / "tinycc.tar.gz"
    if not archive.exists():
        urllib.request.urlretrieve(pin["archive"], archive)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != pin["sha256"]:
        raise RuntimeError("TinyCC archive checksum mismatch")
    stage = CACHE / "source"
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir()
    with tarfile.open(archive) as tar:
        tar.extractall(stage, filter="data")
    source = stage / ("tinycc-" + pin["revision"])
    for name in ("xtensa-gen.c", "xtensa-link.c", "riscv32-gen.c", "riscv32-link.c"):
        shutil.copyfile(HERE / name, source / name)
    replace(source / "tcc.h",
            "!defined(TCC_TARGET_X86_64) && !defined(TCC_TARGET_RISCV64)",
            "!defined(TCC_TARGET_X86_64) && !defined(TCC_TARGET_RISCV64) && !defined(TCC_TARGET_XTENSA) && !defined(TCC_TARGET_RISCV32)")
    replace(source / "tcc.h", '# include "riscv64-asm.c"\n#else',
            '# include "riscv64-asm.c"\n#elif defined(TCC_TARGET_XTENSA)\n# include "xtensa-gen.c"\n# include "xtensa-link.c"\n#elif defined(TCC_TARGET_RISCV32)\n# include "riscv32-gen.c"\n# include "riscv32-link.c"\n#else')
    replace(source / "libtcc.c", '#include "riscv64-asm.c"\n#else',
            '#include "riscv64-asm.c"\n#elif defined(TCC_TARGET_XTENSA)\n#include "xtensa-gen.c"\n#include "xtensa-link.c"\n#elif defined(TCC_TARGET_RISCV32)\n#include "riscv32-gen.c"\n#include "riscv32-link.c"\n#else')
    replace(source / "tccgen.c", "    ind = cur_text_section->data_offset;\n    if (sym->a.aligned)",
            "    ind = cur_text_section->data_offset;\n#if defined(TCC_TARGET_XTENSA) || defined(TCC_TARGET_RISCV32)\n"
            "    while (ind & 3) gen_fill_nops(1);\n#endif\n    if (sym->a.aligned)")
    replace(source/"tccgen.c", "    if (t == VT_LLONG)\n        return REG_IRE2;",
            "    if (t == VT_LLONG\n#if defined(TCC_TARGET_XTENSA) || defined(TCC_TARGET_RISCV32)\n        || t == VT_DOUBLE || t == VT_LDOUBLE\n#endif\n       ) return REG_IRE2;")
    replace(source/"tccgen.c", "#ifdef TCC_TARGET_RISCV64\n    case TOK_builtin_va_start:",
            "#if defined(TCC_TARGET_XTENSA) || defined(TCC_TARGET_RISCV32)\n    case TOK_builtin_va_start:\n"
            '        parse_builtin_params(0, "ee");\n        gen_va_start();\n        break;\n#endif\n'
            "#ifdef TCC_TARGET_RISCV64\n    case TOK_builtin_va_start:")
    replace(source/"tcctok.h", "#elif defined TCC_TARGET_RISCV64\n     DEF(TOK_builtin_va_start,",
            "#elif defined TCC_TARGET_RISCV64 || defined TCC_TARGET_XTENSA || defined TCC_TARGET_RISCV32\n     DEF(TOK_builtin_va_start,")
    replace(source/"tcc.h", "/* ------------ c67-gen.c ------------ */",
            "#if defined(TCC_TARGET_XTENSA) || defined(TCC_TARGET_RISCV32)\nST_FUNC void gen_va_start(void);\nST_FUNC void gen_opl_runtime(int op);\n#endif\n\n/* ------------ c67-gen.c ------------ */")
    replace(source/"tccgen.c", "    switch(op) {\n    case '/':\n    case TOK_PDIV:\n        func = TOK___divdi3;",
            "#if defined(TCC_TARGET_XTENSA) || defined(TCC_TARGET_RISCV32)\n    if(op=='*' || (op>=TOK_ULT && op<=TOK_GT)) { gen_opl_runtime(op); return; }\n#endif\n"
            "    switch(op) {\n    case '/':\n    case TOK_PDIV:\n        func = TOK___divdi3;")
    replace(source/"include/tccdefs.h", "#elif defined __riscv\n    typedef char *__builtin_va_list;",
            "#elif defined __XTENSA__\n    typedef struct { char *__va_stk, *__va_reg; int __va_ndx; } __builtin_va_list;\n"
            "#elif defined __riscv\n    typedef char *__builtin_va_list;")
    replace(source/"conftest.c", '    "__riscv",              "TCC_TARGET_RISCV64",',
            '    "__riscv",              "TCC_TARGET_RISCV64",\n    "__XTENSA__",           "TCC_TARGET_XTENSA",')
    replace(source / "tcc.h", '# define ElfW_Rel ElfW(Rel)\n# define SHT_RELX SHT_REL\n# define REL_SECTION_FMT ".rel%s"',
            '# ifdef TCC_TARGET_RISCV32\n# define ElfW_Rel ElfW(Rela)\n# define SHT_RELX SHT_RELA\n# define REL_SECTION_FMT ".rela%s"\n# else\n# define ElfW_Rel ElfW(Rel)\n# define SHT_RELX SHT_REL\n# define REL_SECTION_FMT ".rel%s"\n# endif')
    replace(source / "tccelf.c", '    ehdr.e_flags = EF_RISCV_FLOAT_ABI_DOUBLE;\n#endif',
            '    ehdr.e_flags = EF_RISCV_FLOAT_ABI_DOUBLE;\n#elif defined TCC_TARGET_RISCV32\n    ehdr.e_flags = EF_RISCV_FLOAT_ABI_SINGLE | EF_RISCV_RVC;\n#endif')
    replace(source / "tccgen.c", 'if (vtop->r & VT_SYM)\n\t          greloc(sec, vtop->sym, c, R_DATA_PTR);\n\t        write32le(ptr, val);',
            'if (vtop->r & VT_SYM) {\n#if SHT_RELX == SHT_RELA\n                  greloca(sec, vtop->sym, c, R_DATA_PTR, val); val = 0;\n#else\n                  greloc(sec, vtop->sym, c, R_DATA_PTR);\n#endif\n                }\n                write32le(ptr, val);')
    for condition in ("#if defined TCC_TARGET_ARM64 || defined TCC_TARGET_RISCV64 || defined TCC_TARGET_ARM\n#define gen_cvt_itof1", "#if defined TCC_TARGET_ARM64 || defined TCC_TARGET_RISCV64\n#define gen_cvt_ftoi1"):
        replace(source / "tccgen.c", condition, condition.replace("\n#define", " || defined TCC_TARGET_RISCV32\n#define"))
    (source / "config.h").write_text('''#define TCC_VERSION "0.9.28rc-solaros"
#define CC_NAME CC_gcc
#define CONFIG_TCCDIR "."
#define CONFIG_TCC_PREDEFS 1
''')
    run("cc", "-DC2STR", "conftest.c", "-o", "c2str", cwd=source)
    run(source / "c2str", "include/tccdefs.h", "tccdefs_.h", cwd=source)
    from support_build import prepare_support
    prepare_support(HERE,CACHE,source,ROOT,target)
    shutil.copyfile(HERE/"support-bridge.c",source/"support-bridge.c")
    shutil.copyfile(HERE/"standard-bridge.c",source/"standard-bridge.c")
    (source/"standard_runtime.inc").write_text(json.dumps((HERE/"sdk_runtime.c").read_text())+"\n")
    with (source/"libtcc.c").open("a") as stream:
        stream.write('\n#include "support-bridge.c"\n')
        stream.write('\n#include "standard-bridge.c"\n')
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path)
    parser.add_argument("--s3-check", action="store_true", help="cross-compile the compiler core for ESP32-S3")
    parser.add_argument("--gcc-provider", action="store_true", help="build the unchanged GCC hello-library for hardware tests")
    parser.add_argument("--target", choices=("xtensa", "riscv32"), default="xtensa")
    args = parser.parse_args()
    if args.target != "xtensa" and (args.s3_check or args.gcc_provider):
        parser.error("--s3-check and --gcc-provider are ESP32-S3 checks")
    source = prepare(args.archive, args.target)
    flags = ["-std=gnu11", "-O2", "-g", "-DTCC_TARGET_" + args.target.upper() + "=1",
             "-DCONFIG_TCC_STATIC=1", "-DCONFIG_TCC_SEMLOCK=0",
             "-DCONFIG_TCC_BACKTRACE=0", "-DCONFIG_TCC_BCHECK=0"]
    core = CACHE / ("libtcc-" + args.target + ".o")
    driver = CACHE / ("solar-tcc" if args.target == "xtensa" else "solar-tcc-riscv32")
    run("cc", *flags, "-c", "libtcc.c", "-o", core, cwd=source)
    run("cc", *flags, "-I", source, HERE / "driver.c", core,
        "-lm", "-ldl", "-o", driver, cwd=source)
    run("cc", "-std=c11", "-O2", "-g", "-Wall", "-Wextra", "-DSOLAR_TCC_MODULE_TOOL",
        "-I", source, HERE / "module.c", "-o", CACHE / "module")
    run("cc", "-std=c11", "-O2", "-include", "stdbool.h", "-I", ROOT / "tests/host",
        "-I", ROOT / "include", "-I", ROOT / "src/services",
        HERE / "elf_check.c", ROOT / "src/services/solar_os_native_elf.c", "-o", CACHE / "elf-check")
    cc = Path.home() / ".platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-gcc"
    if args.s3_check:
        cross_flags = flags[:1] + ["-Os", "-g0", "-fPIC", "-ffunction-sections", "-fdata-sections",
                                  "-fstack-usage", *flags[3:]]
        run(cc, *cross_flags, "-c", source / "libtcc.c", "-o", CACHE / "libtcc-on-s3.o")
        run(cc, *cross_flags, "-I", source, "-c", HERE / "host_width.c", "-o", CACHE / "host-width.o")
        run(cc, "-std=c11", "-Os", "-I", source, "-c", HERE / "module.c", "-o", CACHE / "module-on-s3.o")
    if args.gcc_provider:
        run(cc, "-std=c11", "-Os", "-fPIC", "-fvisibility=hidden", "-I", ROOT / "include",
            "-I", ROOT / "modules/examples/hello-library/main", "-c",
            ROOT / "modules/examples/hello-library/main/hello_library.c", "-o", CACHE / "hello-library-gcc.o")
        run(cc, "-nostdlib", "-nostartfiles", "-shared", "-Wl,-Bsymbolic", "-Wl,-e,main",
            "-Wl,-T," + str(ROOT / "modules/espdl/layout.ld"), CACHE / "hello-library-gcc.o",
            "-o", CACHE / "hello-library.raw.elf")
        import sys
        sys.path.insert(0,str(ROOT/"scripts"))
        from pack_native_sdk import pack_elf
        (CACHE/"hello-library.library.elf").write_bytes(pack_elf(
            (CACHE/"hello-library.raw.elf").read_bytes(),ROOT/"modules/examples/hello-library/module.toml"))
    print(driver)


if __name__ == "__main__":
    main()
