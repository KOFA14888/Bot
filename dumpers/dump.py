
# ================================================================================
# Telegram Hub: @imguisource_bot / ImGui Source @ImGui_Source_FIXNEY / shit src 🧨 @il2cpp_src
# ================================================================================

"""Read a local ARM32/ARM64 Unity library or select it from an APK."""

import argparse
import pathlib
import runpy
import sys

from library_input import APK_PATHS, InputError, check_library, open_library


def main():
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Full dumps include dump.cs, api.h, il2cpp-layouts.h, stringliterals.json, script.json and il2cpp.h. "
        "Literal offsets and lengths are byte positions and sizes in metadata.raw."
    ))
    parser.add_argument("source", type=pathlib.Path, help="libunity.so or APK")
    parser.add_argument("-o", "--output", type=pathlib.Path, help="new dump directory")
    parser.add_argument(
        "--check", action="store_true",
        help="validate the selected ELF headers and segments without creating a dump",
    )
    parser.add_argument(
        "--declarations-only", action="store_true",
        help="write a compact dump.cs and manifest without native API analysis",
    )
    parser.add_argument(
        "--api-only",
        action="store_true",
        help="skip metadata; resolver needs managed callers and will be absent",
    )
    parser.add_argument(
        "--arch",
        choices=APK_PATHS,
        help="APK selection; defaults to arm64 if both are present",
    )
    args = parser.parse_args()
    if args.check and (args.output or args.api_only or args.declarations_only):
        parser.error("--check cannot be combined with output options")
    if args.api_only and args.declarations_only:
        parser.error("--declarations-only cannot be combined with --api-only")
    try:
        with open_library(args.source, args.arch) as (arch, stream, size):
            print("Selected", arch, flush=True)
            if args.check:
                count, mapped, digest = check_library(stream, arch, size)
                print(f"ELF headers OK: {size} bytes, {count} PT_LOAD, {mapped} bytes mapped")
                print("SHA256", digest)
                return
    except InputError as exc:
        parser.error(str(exc))
    engine = pathlib.Path(__file__).with_name("elf" + arch[-2:] + ".py")
    sys.argv = [str(engine), str(args.source.resolve())]
    if args.output:
        sys.argv += ["-o", str(args.output)]
    if args.api_only:
        sys.argv.append("--api-only")
    if args.declarations_only:
        sys.argv.append("--declarations-only")
    runpy.run_path(str(engine), run_name="__main__")


if __name__ == "__main__":
    main()
