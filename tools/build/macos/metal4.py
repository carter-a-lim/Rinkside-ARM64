"""Package a Metal 4-only game helper, keeping the original macOS 15 bundle intact."""
import argparse
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
DIRECT = ROOT / "shared/renderer/direct"
MODULE = "librexgpu-xenos-metal.dylib"
FACTORY = "metal_xenos_graphics_driver.cpp.o"


def output(*args, cwd=None):
    return subprocess.check_output(args, cwd=cwd, text=True)


def run(*args, cwd=None):
    subprocess.run(args, cwd=cwd, check=True)


def build_driver(build, work, binary, libraries):
    # Ninja lists the actual toolchain, SDK includes and linked libraries for
    # this build. Ignore the C++ precompiled header for the Objective-C++ copy.
    commands = output("ninja", "-t", "commands", "nhllegacy", cwd=build).splitlines()
    compile_cmd = shlex.split(next(c for c in commands if FACTORY + " -c " in c))
    link_line = next(c for c in commands if "-install_name @rpath/" + MODULE in c)
    link = shlex.split(next(c for c in link_line.split(" && ") if "-install_name" in c))
    source = (build / compile_cmd[-1]).read_text()
    native = "  return std::make_unique<::rex::graphics::metal::MetalCommandProcessor>"
    if source.count(native) != 1:
        raise RuntimeError("Unrecognized SDK command processor factory")
    hook = """  if (auto direct = TryDirect(this, title_info_, *physical_memory_, *write_watch_, *guest_interrupts_))
    return direct;
"""
    driver = work / "driver.mm"
    driver.write_text('#include "direct_command_processor.inc"\n' + source.replace(native, hook + native))
    flags = ["-I" + str(p) for p in [DIRECT, ROOT / "shared/gpu/macos"]]
    end = compile_cmd.index("-MD")
    if "-Winvalid-pch" in compile_cmd:
        end = compile_cmd.index("-Winvalid-pch")
    flags.extend(["-DRINKSIDE_METAL4=1", "-mmacosx-version-min=26.0"])
    link = ["-mmacosx-version-min=26.0" if a.startswith("-mmacosx-version-min=") else a for a in link]
    run(*compile_cmd[:end], *flags, "-fobjc-arc", "-Wno-missing-field-initializers",
        "-c", driver, "-o", work / "driver.o", cwd=build)

    link[link.index("-o") + 1] = str(binary)
    index = next(i for i, value in enumerate(link) if value.endswith("/" + FACTORY))
    link[index] = work / "driver.o"
    run(*link, *libraries, cwd=build)
    changes = []
    for entry in output("otool", "-l", binary).split("cmd LC_RPATH")[1:]:
        changes.extend(["-delete_rpath", entry.split("path ")[1].split(" (offset")[0]])
    run("install_name_tool", *changes, "-add_rpath", "@executable_path", binary)
    run("codesign", "-fs", "-", binary)


def relocate(binary, folder, prefix, seen):
    changes = []
    for line in output("otool", "-L", binary).splitlines()[2:]:
        old = line.strip().split(" (compatibility")[0]
        if not any(name in old for name in ("libglslang", "libSPIRV-Tools", "libspirv-cross")):
            continue
        name = Path(old).name
        changes.extend(["-change", old, "@loader_path/" + name])
        if name not in seen:
            seen.add(name)
            dest = folder / name
            shutil.copyfile(prefix / "lib" / name, dest)
            relocate(dest, folder, prefix, seen)
    if binary.name != MODULE:
        changes.extend(["-id", "@rpath/" + binary.name])
    if changes:
        run("install_name_tool", *changes, binary)
    run("codesign", "-fs", "-", binary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, default=os.getenv("RINKSIDE_METAL4_PREFIX") or None)
    parser.add_argument("--build", type=Path, default=ROOT / "out/macos")
    args = parser.parse_args()
    prefix = args.prefix.resolve() if args.prefix else None
    build = args.build.resolve()
    out = ROOT / "out/metal4"
    run("cmake", "-S", DIRECT / "metal4", "-B", out, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DRINKSIDE_METAL4_PREFIX=" + (str(prefix) if prefix else ""))
    run("cmake", "--build", out, "--target", "rinkside_metal4", "--parallel", os.getenv("NHL_BUILD_JOBS", "6"))
    libs = [out / "librinkside_metal4.a", *(out / "shader-libraries.txt").read_text().splitlines()]
    with tempfile.TemporaryDirectory(dir=out) as temp:
        work = Path(temp)
        app = work / "RinkSide Metal 4.app"
        shutil.copytree(build / "RinkSide.app", app, symlinks=True)
        binary = app / "Contents/MacOS" / MODULE
        build_driver(build, work, binary, libs)
        if prefix:
            relocate(binary, binary.parent, prefix, set())
        else:
            shutil.copytree(out / "licenses", app / "Contents/Resources/Metal4-Licenses")
        run("plutil", "-replace", "LSMinimumSystemVersion", "-string", "26.0", app / "Contents/Info.plist")
        run("codesign", "-fs", "-", app)
        run("codesign", "--verify", "--deep", "--strict", app)
        dest = out / app.name
        if dest.exists():
            dest.rename(work / "old.app")
        app.rename(dest)
        print(dest)


if __name__ == "__main__":
    main()
