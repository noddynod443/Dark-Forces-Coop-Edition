"""Build a private Windows x64 TFE executable using an installed MSYS2 toolchain."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import subprocess
from xml.etree import ElementTree


SUBPROJECT = Path(__file__).resolve().parents[1]
WINDOWS_HEADERS_FIRST = {"TFE_FileSystem/fileutil.cpp": "windows.h", "TFE_FileSystem/paths.cpp": "shlwapi.h",
                         "TFE_System/log.cpp": "windows.h", "TFE_Ui/ui.cpp": "shlobj.h"}


def project_sources(source):
    project = ElementTree.parse(source / "TheForceEngine.vcxproj")
    entries = [node.attrib["Include"].replace("\\", "/") for node in project.findall(".//{*}ClCompile[@Include]")]
    # Preserve the native editor modules referenced by the Windows application.
    # Use the existing AngelScript GNU x64 unit instead of the MSVC MASM unit.
    entries.sort(key=lambda name: name.startswith("TFE_Editor/"))
    return [source / name.replace("as_callfunc_x64_msvc.cpp", "as_callfunc_x64_mingw.cpp") for name in entries]


def dependency_paths(path):
    if not path.is_file():
        return ()
    body = path.read_text(encoding="utf-8").split(": ", maxsplit=1)[-1]
    body = body.replace("\\\n", " ")
    return [Path(item.replace(r"\ ", " ")) for item in re.findall(r"(?:\\ |[^\s])+", body)]


def compile_source(task, *, source, out, compiler, environment, flags, includes):
    unit, target = task
    dependency = target.with_suffix(".d")
    paths = dependency_paths(dependency)
    driver = compiler / ("gcc.exe" if unit.suffix == ".c" else "g++.exe")
    standard = "gnu11" if unit.suffix == ".c" else "gnu++17"
    # These files import namespace std before the Windows RPC headers. Load
    # their own platform headers first to avoid the C++17 std::byte ambiguity.
    name = unit.relative_to(source).as_posix()
    header = WINDOWS_HEADERS_FIRST.get(name)
    first = ["-include", header] if header else []
    if name == "TFE_Ui/ui.cpp":
        first.append("-DSTRSAFE_NO_DEPRECATE")
    if name == "TFE_System/CrashHandler/crashHandlerWin32.cpp":
        compat = Path(__file__).with_name("mingw_crash_compat.h")
        first.extend(["-include", str(compat)])
        if compat not in paths:
            paths = ()
    if target.is_file() and paths and unit.resolve() == paths[0].resolve() and all(
        path.is_file() and path.stat().st_mtime_ns < target.stat().st_mtime_ns for path in paths
    ):
        return None
    command = [str(driver), f"-std={standard}", *flags, *includes, *first, "-MMD", "-MF", str(dependency),
               "-c", str(unit), "-o", str(target)]
    result = subprocess.run(command, cwd=out, env=environment, capture_output=True, text=True, errors="replace")
    log = out / "logs" / (target.stem + ".log")
    log.write_text(result.stdout + result.stderr, encoding="utf-8")
    if result.returncode:
        return name, log
    return None


def build(source, out, compiler, jobs, remaster_codecs=None):
    source = source / "TheForceEngine"
    environment = {**os.environ, "PATH": str(compiler) + ";" + os.environ["PATH"]}
    # Upstream maps strcasecmp to _stricmp on Windows. The MinGW header must
    # declare its inline wrapper first, or the macro turns it into recursion.
    flags = ["-O2", "-ftrivial-auto-var-init=zero", "-include", "string.h",
             "-DNDEBUG", "-D_WINDOWS", "-DWIN32_OPENGL", "-DGLEW_STATIC",
             "-DBUILD_FORCE_SCRIPT", "-DBUILD_SYSMIDI", "-D__WINDOWS_MM__", "-DASMJIT_EMBED", "-DASMJIT_STATIC",
             "-DASMJIT_NO_FOREIGN"]
    includes = [f"-I{source / path}" for path in (".", "sdl2_win32/include", "TFE_ForceScript/Angelscript/angelscript/include",
                                               "TFE_ForceScript/Angelscript/add_on")]
    if remaster_codecs:
        flags += ["-DTFE_ENABLE_REMASTER_MOVIES"]
    units = project_sources(source)
    config = {"source": str(source), "compiler": str(compiler), "flags": flags, "includes": includes}
    if remaster_codecs:
        config["remaster_codecs"] = str(remaster_codecs)
    out.mkdir(parents=True, exist_ok=True)
    manifest = out / "build-config.json"
    if manifest.exists() and json.loads(manifest.read_text(encoding="utf-8")) != config:
        raise ValueError("Choose a fresh output directory for a different source, compiler, or build configuration")
    manifest.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
    (out / "logs").mkdir(exist_ok=True)
    (out / "obj").mkdir(exist_ok=True)
    objects = [out / "obj" / f"{index:03}-{unit.stem}.o" for index, unit in enumerate(units)]
    options = dict(source=source, out=out, compiler=compiler, environment=environment, flags=flags, includes=includes)
    print(f"Compiling {len(units)} source units with {jobs} workers. Logs are in {out / 'logs'}", flush=True)
    with ThreadPoolExecutor(max_workers=jobs) as workers:
        failures = [result for result in workers.map(lambda task: compile_source(task, **options), zip(units, objects))
                    if result]
    if failures:
        for unit, log in failures:
            print(f"{unit}: {log}")
        return 1
    library = source / "sdl2_win32/lib/x64"
    executable = out / "DarkForcesCoop.exe"
    command = ["-mwindows", "-static-libstdc++", "-static-libgcc", "-o", str(executable), *map(str, objects),
               "-lmingw32", "-lSDL2main", str(library / "SDL2.lib"), str(library / "SDL2_image.lib"), "-lopengl32",
               "-lwinmm", "-lshlwapi", "-lole32", "-luuid", "-lshell32", "-lcomdlg32", "-limm32", "-lws2_32", "-lbcrypt", "-lcrypt32", "-liphlpapi",
               "-static", "-lwinpthread"]
    if remaster_codecs:
        codec_source = source / "TFE_DarkForces/Landru/TheoraPlay/theoraplay.c"
        codec_target = out / "obj/theoraplay.o"
        codec_log = out / "logs/theoraplay.log"
        codec_libraries = [remaster_codecs / "lib" / name for name in ("libtheoradec.a", "libvorbis.a", "libogg.a")]
        if not all(path.is_file() for path in codec_libraries) or not codec_source.is_file():
            raise ValueError("Remaster codecs require the bundled TheoraPlay source and static MinGW Ogg, Theora and Vorbis packages")
        with codec_log.open("w", encoding="utf-8") as log:
            result = subprocess.run([str(compiler / "gcc.exe"), "-O2",
                                     f"-fmacro-prefix-map={source}=TheForceEngine", f"-I{remaster_codecs / 'include'}",
                                     "-c", str(codec_source), "-o", str(codec_target)],
                                    env=environment, stdout=log, stderr=subprocess.STDOUT)
        if result.returncode:
            print(codec_log)
            return result.returncode
        command.extend(map(str, (codec_target, *codec_libraries)))
    # A response file avoids Windows' length cap for a command with 300 objects.
    response = out / "link.rsp"
    response.write_text("\n".join('"' + item.replace("\\", "/") + '"' for item in command) + "\n", encoding="utf-8")
    result = subprocess.run([str(compiler / "g++.exe"), f"@{response}"], cwd=out, env=environment,
                            capture_output=True, text=True, errors="replace")
    (out / "link.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    if result.returncode:
        print(out / "link.log")
    else:
        print(executable)
    return result.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=SUBPROJECT / "engine")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--compiler-bin", type=Path, default=Path("C:/msys64/mingw64/bin"))
    parser.add_argument("--jobs", type=int, choices=range(1, 13), default=6)
    parser.add_argument("--remaster-codecs", type=Path,
                        help="MinGW prefix with static libogg, libtheoradec and libvorbis for HD movies")
    args = parser.parse_args()
    codecs = args.remaster_codecs.resolve(strict=True) if args.remaster_codecs else None
    return build(args.source.resolve(strict=True), args.out.resolve(), args.compiler_bin.resolve(strict=True), args.jobs, codecs)


if __name__ == "__main__":
    raise SystemExit(main())
