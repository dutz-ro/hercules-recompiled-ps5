#!/usr/bin/env python3
"""Link the Vulkan-only Hercules build with Longshot Oberon's PS5 RADV.

OpenGL/Mesa-GL is deliberately not linked into this variant. Unused GL/EGL
entry points referenced by the retained GL backend get inert link stubs; the
active Vulkan path never calls them. RADV itself uses the tested PS5_Vulkan
link recipe (platform heap, libc shims, libc++, AGC and VideoOut).
"""
from __future__ import annotations

import os
import re
import subprocess
from pathlib import Path


def _run(cmd, *, env=None, capture=False):
    r = subprocess.run([str(x) for x in cmd], env=env, capture_output=capture, text=capture)
    if r.returncode != 0:
        if capture:
            print((r.stdout or "")[-4000:])
            print((r.stderr or "")[-12000:])
        raise RuntimeError(f"command failed ({r.returncode}): {' '.join(map(str, cmd[:8]))} ...")
    return r.stdout if capture else ""


def _names(text):
    out = set()
    for line in text.splitlines():
        parts = line.split()
        if parts:
            out.add(parts[-1].split("@")[0])
    return out


def link_radv(*, objects, crt, out: Path, sdk: Path, vulkan: Path, archive: Path,
              opengl_prefix: Path, zlib: Path, clang: Path, ps5app: Path) -> tuple[Path, list[Path]]:
    out = Path(out)
    work = out / "link"
    work.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, PS5_PAYLOAD_SDK=str(sdk), PS5_CLANG=str(clang),
               PATH=str(clang.parent) + ":" + os.environ.get("PATH", "/usr/bin:/bin"))
    nm = sdk / "bin" / "llvm-nm"
    lld = sdk / "bin" / "prospero-lld"
    platform = sdk / "target" / "lib" / "libps5platform.a"
    libdir = sdk / "target" / "lib"
    stubdir = work / "stubs"
    stubdir.mkdir(parents=True, exist_ok=True)
    stubs = []
    for library, source_name in (("libSceAgc", "agc_canary_link_stub.c"),
                                 ("libSceAgcDriver", "agc_driver_canary_link_stub.c")):
        source = vulkan / "vendor" / "ps5" / "sdk" / "stubs" / source_name
        obj = stubdir / f"{library}_stub.o"
        so = stubdir / f"{library}.so"
        _run(["sh", ps5app / "tooling" / "prospero-clang18", "-std=c11", "-O2", "-fPIC",
              "-c", source, "-o", obj], env=env)
        _run([lld, "--shared", "-soname", f"{library}.prx", "-o", so, obj], env=env)
        stubs.append(so)
    for path in (nm, lld, platform, archive, *stubs):
        if not path.is_file():
            raise RuntimeError(f"missing RADV link input: {path}")

    # Inert definitions for the retained, but inactive, GL backend. Vulkan-only
    # means Mesa GL's duplicate NIR/runtime symbols never enter the link.
    objects = [Path(p) for p in objects]
    undefined = _names(_run([nm, "--undefined-only", *objects], env=env, capture=True))
    gl_names = sorted(n for n in undefined if re.match(r"^(gl|egl)[A-Z0-9]", n))
    gl_stub = out / "gen" / "gl_link_stubs.c"
    gl_stub.parent.mkdir(parents=True, exist_ok=True)
    gl_stub.write_text("/* Generated for the Vulkan-only link: inactive GL entry points. */\n"
                       "#include <stdint.h>\n#include <errno.h>\n#include <unistd.h>\n" +
                       "".join(f"__attribute__((visibility(\"hidden\"))) uintptr_t {n}(void) {{ return 0; }}\n" for n in gl_names) +
                       "__attribute__((visibility(\"hidden\"))) int setpgid(pid_t pid, pid_t pgid) { (void)pid; (void)pgid; errno = ENOSYS; return -1; }\n"
                       "__attribute__((visibility(\"hidden\"))) long pathconf(const char *path, int name) { (void)path; (void)name; errno = 0; return -1; }\n")
    gl_obj = work / "gl_link_stubs.o"
    _run(["sh", ps5app / "tooling" / "prospero-clang18", "-std=c11", "-O1", "-g0",
          "-c", gl_stub, "-o", gl_obj], env=env)
    print(f"ps5-vk: {len(gl_names)} inert GL/EGL link stubs", flush=True)

    builtins = Path(_run([clang, "--print-resource-dir"], env=env, capture=True).strip()) / \
        "lib" / "linux" / "libclang_rt.builtins-x86_64.a"
    native = vulkan / "tooling" / "native"
    flags = ["--wrap=pthread_create", "--wrap=pthread_join", "--wrap=pthread_detach",
             "--wrap=fclose", "--wrap=fflush"]
    for name in ("malloc", "calloc", "realloc", "free", "posix_memalign", "aligned_alloc", "memalign",
                 "malloc_usable_size", "reallocf", "reallocarray", "getline", "getdelim",
                 "exit", "_exit", "abort"):
        flags.append(f"--wrap={name}")
    defsym_names = (
        "qsort_r mkstemps openlog popen pclose open_memstream __xuname __assert __memset_chk "
        "regcomp regexec regfree regerror localtime_r newlocale freelocale strtod_l strtof_l dladdr "
        "utimensat localeconv_l strtoll_l strtoull_l strtold_l snprintf_l sscanf_l asprintf_l strcoll_l "
        "strxfrm_l strftime_l wcscoll_l wcsxfrm_l btowc_l wctob_l iswctype_l mbrlen_l mbrtowc_l "
        "mbsrtowcs_l mbsnrtowcs_l wcrtomb_l wcsnrtombs_l mbtowc_l ___mb_cur_max_l ___runetype_l "
        "___tolower_l ___toupper_l __runes_for_locale catopen catgets catclose backtrace "
        "backtrace_symbols_fd __cxa_thread_atexit_impl"
    ).split()
    defsym_names += (
        "arc4random arc4random_buf arc4random_uniform gmtime_r statvfs fstatvfs futimens clock_nanosleep "
        "getaddrinfo freeaddrinfo if_nameindex if_freenameindex opendir fdopendir readdir rewinddir dirfd "
        "closedir nl_langinfo nl_langinfo_l getpwuid_r posix_fallocate access openat unlinkat fchmodat "
        "fstatat mkdirat renameat memfd_create fork"
    ).split()
    for name in defsym_names:
        flags.append(f"--defsym={name}=ps5_{name}")
    platform_symbols = _run([nm, "--defined-only", platform], env=env, capture=True)
    if re.search(r"\bT ps5_localeconv$", platform_symbols, re.M):
        flags.append("--defsym=localeconv=ps5_localeconv")
    for name in ("strcasestr", "mkstemp", "readlink", "link", "symlink"):
        if re.search(rf"\bT ps5_{name}$", platform_symbols, re.M):
            flags.append(f"--defsym={name}=ps5_{name}")
    local_map = work / "radv-platform-local.map"
    local_map.write_text("{\n    local:\n" + "".join(
        f"        {flag[len('--defsym='):].split('=', 1)[0]};\n"
        for flag in flags if flag.startswith("--defsym=")) +
        "        gl*;\n        egl*;\n        pathconf;\n        setpgid;\n        isatty;\n        syslog;\n        vsyslog;\n};\n")
    flags += ["--version-script", str(local_map)]

    sos = sorted((sdk / "target" / "lib").glob("*.so"), key=lambda p: p.name)
    exported = set()
    for so in [*sos, *stubs]:
        if so.name in ("libkernel_sys.so", "libScePosixForWebKit.so"):
            continue
        exported |= _names(_run([nm, "-D", "--defined-only", so], env=env, capture=True))

    pie = work / "llvm-pie.elf"
    base = [lld, "--error-limit=0", "-L", native, "-T", vulkan / "tooling" / "psbc" / "ps5-pie-unwind.ld",
            "--eh-frame-hdr", *flags,
            "--version-script", native / "app-symbols.map", "--exclude-libs=ALL", "--gc-sections",
            "-e", "_start", f"-Map={work / 'hercules-vk.map'}", "-o", pie,
            *[Path(p) for p in crt], *objects, gl_obj,
            *stubs, "--whole-archive", archive, "--no-whole-archive",
            "-L", libdir,
            "--start-group", libdir / "libc++.a", libdir / "libc++abi.a", libdir / "libunwind.a",
            libdir / "libpthread.a", builtins, platform, "--end-group", "--as-needed", *sos]
    print(f"ps5-vk: linking {len(objects)} runtime objects + RADV ({archive.stat().st_size/1e6:.0f} MB) ...", flush=True)
    _run(base, env=env)

    weak_rsp = work / "weak.rsp"
    weak = set()
    for line in _run([nm, "-D", "--undefined-only", pie], env=env, capture=True).splitlines():
        p = line.split()
        if len(p) >= 2 and p[0] in ("w", "v"):
            weak.add(p[1].split("@")[0])
    weak_rsp.write_text("".join(f"--defsym={s}=0\n" for s in sorted(weak - exported)))
    if weak_rsp.stat().st_size:
        print(f"ps5-vk: binding {len(weak - exported)} unresolved weak references to null", flush=True)
        _run([*base, f"@{weak_rsp}"], env=env)

    strong = set()
    for line in _run([nm, "-D", "--undefined-only", pie], env=env, capture=True).splitlines():
        p = line.split()
        if len(p) >= 2 and p[0] == "U":
            strong.add(p[1].split("@")[0])
    null = sorted(strong - exported)
    if null:
        raise RuntimeError("imports with no loaded-module export: " + " ".join(null[:80]))
    print(f"ps5-vk: linked {pie.stat().st_size/1e6:.1f} MB; imports checked", flush=True)
    return pie, stubs
