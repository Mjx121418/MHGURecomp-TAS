#!/usr/bin/env python3
"""Pack read-only ext4 images for the ARM64 TAS Studio VM."""

import argparse
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import tempfile


BLOCK = 4096


def pack(source, image):
    # Match the ext4 layout used by MHGURecomp-vm's runtime and asset disks.
    blocks, entries = 0, 0
    for path in source.rglob("*"):
        entries += 1
        blocks += (path.lstat().st_size + BLOCK - 1) // BLOCK
    blocks += max(64 * 1024**2 // BLOCK, blocks // 16)
    image.parent.mkdir(parents=True, exist_ok=True)
    if image.exists():
        raise FileExistsError(image)
    with tempfile.TemporaryDirectory(prefix=f".{image.name}-", dir=image.parent) as work:
        pending = Path(work) / "image"
        with pending.open("wb") as file:
            file.truncate(blocks * BLOCK)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext4", "-b", str(BLOCK), "-m", "0",
                        "-N", str(max(2048, entries + 1024)), "-O", "^has_journal",
                        "-E", "lazy_itable_init=0,no_copy_xattrs", "-d", source, pending], check=True)
        subprocess.run(["e2fsck", "-fn", pending], check=True)
        os.link(pending, image)
    print(image)


def linked_libraries(binary):
    for line in subprocess.check_output(["ldd", binary], text=True).splitlines():
        if "=> not found" in line:
            raise RuntimeError(f"Missing dependency for {binary}: {line.strip()}")
        match = re.search(r"(?:=>\s+|^\s*)(/\S+)\s+\(", line)
        if match:
            yield Path(match.group(1))


def find_driver(manifest, driver):
    path = manifest.resolve().parent / driver
    if path.is_file():
        return path
    if driver.parent == Path("."):
        for line in subprocess.check_output(["ldconfig", "-p"], text=True).splitlines():
            fields = line.split()
            if fields and fields[0] == driver.name:
                return Path(fields[-1])
    raise FileNotFoundError(f"Could not find the Lavapipe library {driver}")


def stage_runtime(root, args):
    def install(source, target):
        dest = root / str(target).lstrip("/")
        if not dest.exists():
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, dest)

    manifest = json.loads(args.vulkan_manifest.read_text())
    driver = find_driver(args.vulkan_manifest, Path(manifest["ICD"]["library_path"]))
    if "vulkan_lvp" not in driver.name:
        raise ValueError(f"Expected a Lavapipe manifest, found {driver}")
    binaries = [(args.build / "mhgurecomp", "/opt/mhgu/mhgurecomp"),
                (args.build / "mhgugame.so", "/opt/mhgu/mhgugame.so"),
                (driver, "/opt/mhgu/libvulkan_lvp.so")]
    for tool in ("sh", "mount", "mkdir", "cp", "sleep"):
        source = shutil.which(tool)
        if source is None:
            raise FileNotFoundError(tool)
        binaries.append((Path(source), f"/bin/{tool}"))
    for source, target in binaries:
        with source.open("rb") as file:
            header = file.read(20)
        if not (header.startswith(b"\x7fELF\x02\x01") and header[18:20] == b"\xb7\x00"):
            raise ValueError(f"Expected an ARM64 Linux binary: {source}")
        install(source, target)
        for dependency in linked_libraries(source):
            if dependency.is_relative_to("/lib") or dependency.is_relative_to("/usr/lib"):
                install(dependency, dependency)
            else:
                install(dependency, f"/opt/mhgu/lib/{dependency.name}")

    for name in ("dev", "proc", "sys", "run", "data"):
        (root / name).mkdir()
    (root / "tmp").symlink_to("run/tmp")
    install(Path(__file__).with_name("guest-init.sh"), "/sbin/init")
    (root / "sbin/init").chmod(0o755)
    bundle = root / "opt/mhgu"
    manifest["ICD"]["library_path"] = "/opt/mhgu/libvulkan_lvp.so"
    (bundle / "lavapipe.json").write_text(json.dumps(manifest) + "\n")
    if args.starting_save is not None:
        if not (args.starting_save / "save_0").is_dir():
            raise ValueError("Use the starting save directory that contains save_0")
        shutil.copytree(args.starting_save, bundle / "starting-save")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    assets = modes.add_parser("assets", help="pack a game dump containing exefs/ and romfs/")
    assets.add_argument("image", type=Path)
    assets.add_argument("--game", type=Path, required=True)
    runtime = modes.add_parser("runtime", help="pack the ARM64 TAS build and Lavapipe")
    runtime.add_argument("image", type=Path)
    runtime.add_argument("--build", type=Path, required=True)
    runtime.add_argument("--vulkan-manifest", type=Path, required=True)
    runtime.add_argument("--starting-save", type=Path)
    args = parser.parse_args()
    if not shutil.which("mke2fs") or not shutil.which("e2fsck"):
        parser.error("mke2fs and e2fsck from e2fsprogs are required")
    if args.mode == "assets":
        if not (args.game / "exefs/main").is_file() or not (args.game / "romfs").is_dir():
            parser.error("Use the game directory containing exefs/ and romfs/")
        pack(args.game, args.image)
    else:
        if platform.system() != "Linux" or platform.machine() not in {"aarch64", "arm64"}:
            parser.error("Package the runtime on ARM64 Linux")
        with tempfile.TemporaryDirectory(prefix="mhgu-vz-runtime-") as work:
            root = Path(work)
            stage_runtime(root, args)
            pack(root, args.image)


if __name__ == "__main__":
    main()
