"""Puts an edited shader into the game without the whole shader cache compiled anew (minutes).

The Community Shaders fork drops its disk cache when any shader source differs from those it was
made with (ShaderCache::ShaderSourcesDigest). For a shader nothing includes, only its own cached
shaders are out of date: those are deleted, and the cache is told the new sources.
Not for an include (.hlsli): the cache can't tell which shaders use it.

    uv run python shader_edit.py E:/projects/CommunityShaders-Seamless/package/Shaders/DistantTree.hlsl
"""

import configparser
import os
import shutil
import sys
from pathlib import Path

DATA = Path(os.environ.get("SKYRIM_DATA", r"E:\SteamLibrary\steamapps\common\Skyrim Special Edition\Data"))
INFO = DATA / "ShaderCache" / "Info.ini"
MASK = (1 << 64) - 1


def fnv(data: bytes) -> int:
    """MSVC's std::hash of a string: FNV-1a over its bytes."""
    h = 0xCBF29CE484222325
    for byte in data:
        h = ((h ^ byte) * 0x100000001B3) & MASK
    return h


def digest() -> str:
    total = 0
    for folder, _, names in os.walk(DATA / "Shaders"):
        for name in names:
            if name.endswith((".hlsl", ".hlsli")):
                file = Path(folder) / name
                # As the DLL walks it: from the game's folder, the start as written there.
                seen = "Data/Shaders\\" + str(file.relative_to(DATA / "Shaders"))
                total += fnv(seen.encode("utf-16-le")) * 31 + fnv(file.read_bytes())
    return f"{total & MASK:016X}"


def cached() -> configparser.ConfigParser:
    ini = configparser.ConfigParser(interpolation=None)
    ini.optionxform = str
    ini.read(INFO, encoding="utf-8-sig")
    return ini


def main() -> None:
    source = Path(sys.argv[1])
    assert source.suffix == ".hlsl"
    target = DATA / "Shaders" / source.name
    before = digest()
    if cached()["SeamlessSkyrim"]["ShaderSources"] != before:
        sys.exit("the cache isn't of the shaders in the game now: it will be compiled anew anyway")
    text = INFO.read_text(encoding="utf-8-sig")
    shutil.copyfile(source, target)
    shutil.rmtree(DATA / "ShaderCache" / source.stem, ignore_errors=True)
    INFO.write_text(text.replace(before, digest()), encoding="utf-8")
    print(f"{source.name} in the game; its cached shaders deleted, the rest kept")


if __name__ == "__main__":
    main()
