
# ================================================================================
# Powered by @imguisource_bot | Channels: @ImGui_Source_FIXNEY, @il2cpp_src
# ================================================================================

"""Shared APK selection and ELF input checks for both offline readers."""

from contextlib import contextmanager
import hashlib
import lzma
import os
import struct
import zipfile
import zlib


APK_PATHS = {
    "arm64": "lib/arm64-v8a/libunity.so",
    "arm32": "lib/armeabi-v7a/libunity.so",
}
MAX_SIZE = 1024**3


class InputError(ValueError):
    """The selected file cannot be read as a supported library."""


def elf_arch(header, expected=None):
    if header[:4] != b"\x7fELF":
        raise InputError("Expected an ELF library or an APK")
    if len(header) < 20:
        raise InputError("Truncated ELF header")
    if header[5] != 1:
        raise InputError("Expected a little-endian ELF")
    kind, machine = header[4], int.from_bytes(header[18:20], "little")
    arch = {(1, 40): "arm32", (2, 183): "arm64"}.get((kind, machine))
    if not arch:
        raise InputError(f"Unsupported ELF class={kind}, machine={machine}; expected ARM or AArch64")
    if expected and arch != expected:
        raise InputError(f"Expected {expected}, found {arch} in ELF header")
    return arch


@contextmanager
def open_library(source, requested=None):
    """Expose only the selected member, without extracting files to disk."""
    try:
        if not source.is_file():
            raise InputError(f"Input file not found: {source}")
        with source.open("rb") as stream:
            prefix = stream.read(20)
            stream.seek(0)
            if prefix.startswith(b"\x7fELF"):
                arch = elf_arch(prefix, requested)
                size = os.fstat(stream.fileno()).st_size
                if size > MAX_SIZE:
                    raise InputError("Library exceeds 1 GiB")
                yield arch, stream, size
                return
            if not prefix.startswith(b"PK") and not zipfile.is_zipfile(stream):
                raise InputError("Expected an ELF library or an APK")
            with zipfile.ZipFile(stream) as apk:
                names = apk.namelist()
                available = [a for a, path in APK_PATHS.items() if path in names]
                if not available:
                    raise InputError("No supported libunity.so in APK")
                arch = requested or available[0]
                path = APK_PATHS[arch]
                if arch not in available:
                    raise InputError(f"APK lacks {path}; available: {', '.join(available)}")
                if names.count(path) != 1:
                    raise InputError(f"Duplicate APK entry: {path}")
                item = apk.getinfo(path)
                if item.file_size > MAX_SIZE:
                    raise InputError("Library exceeds 1 GiB")
                if item.flag_bits & 1:
                    raise InputError(f"Encrypted APK entry: {path}")
                with apk.open(item) as member:
                    yield arch, member, item.file_size
    except (OSError, zipfile.BadZipFile, EOFError, zlib.error, lzma.LZMAError,
            NotImplementedError) as exc:
        raise InputError(f"Cannot read {source}: {exc or type(exc).__name__}") from exc


def validate_elf(stream, arch, file_size):
    """Return normalized PT_LOAD entries, PT_DYNAMIC and mapped image size."""
    header = stream.read(64)
    elf_arch(header, arch)
    arm32 = arch == "arm32"
    header_size = 52 if arm32 else 64
    if len(header) < header_size:
        raise InputError(f"Truncated {arch} ELF header (need {header_size} bytes)")
    if struct.unpack_from("<H", header, 16)[0] != 3:
        raise InputError("Expected an ELF shared object (ET_DYN)")
    if header[6] != 1 or struct.unpack_from("<I", header, 20)[0] != 1:
        raise InputError("Unsupported ELF version")
    if arm32:
        ph = struct.unpack_from("<I", header, 28)[0]
        entry = struct.Struct("<8I")
    else:
        ph = struct.unpack_from("<Q", header, 32)[0]
        entry = struct.Struct("<II6Q")
    ehsize, step, count = struct.unpack_from("<HHH", header, header_size - 12)
    if ehsize != header_size:
        raise InputError(f"Invalid {arch} ELF header size")
    if (step != entry.size or not count or ph < header_size
            or ph + count * step > file_size):
        raise InputError(f"Invalid {arch} ELF program header table")

    stream.seek(ph)
    table = stream.read(count * step)
    if len(table) != count * step:
        raise InputError("Truncated ELF program header table")
    load = []
    dynamic = None
    for i, segment in enumerate(entry.iter_unpack(table)):
        if arm32:
            tag, offset, va, pa, filesz, memsz, flags, align = segment
            segment = tag, flags, offset, va, pa, filesz, memsz, align
        tag, _, offset, _, _, filesz, memsz, _ = segment
        if tag not in (1, 2):
            continue
        if filesz > memsz or offset + filesz > file_size:
            raise InputError(f"Invalid ELF segment {i}: inconsistent file or memory bounds")
        if tag == 1:
            load.append(segment)
        elif dynamic is not None:
            raise InputError("Multiple PT_DYNAMIC segments")
        else:
            dynamic = segment
    if not load or dynamic is None:
        raise InputError("Expected both PT_LOAD and PT_DYNAMIC segments")
    size = max(s[3] + s[6] for s in load)
    if size > MAX_SIZE:
        raise InputError("ELF memory image exceeds 1 GiB")
    _, _, offset, va, _, length, _, _ = dynamic
    if not length or length % (8 if arm32 else 16):
        raise InputError("Invalid PT_DYNAMIC length")
    if not any(
        0 <= va - s[3] == offset - s[2] and va + length <= s[3] + s[5]
        for s in load
    ):
        raise InputError("PT_DYNAMIC is outside file-backed PT_LOAD data")
    return load, dynamic, size


def read_library(source, arch):
    with open_library(source, arch) as (_, stream, size):
        segments = validate_elf(stream, arch, size)
        stream.seek(0)
        data = stream.read(size)
    if len(data) != size:
        raise InputError(f"Truncated library: expected {size} bytes, read {len(data)}")
    return data, *segments


def check_library(stream, arch, size):
    """Check headers and hash the selected library in bounded chunks."""
    load, _, mapped = validate_elf(stream, arch, size)
    stream.seek(0)
    digest = hashlib.sha256()
    remaining = size
    while remaining:
        chunk = stream.read(min(remaining, 1024**2))
        if not chunk:
            raise InputError(f"Truncated library: {remaining} bytes missing")
        digest.update(chunk)
        remaining -= len(chunk)
    return len(load), mapped, digest.hexdigest()
