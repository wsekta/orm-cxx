"""Build reproducible release sources and central-registry recipe submissions."""

import argparse
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tarfile
import zipfile
from pathlib import PurePosixPath

ROOT = Path(__file__).resolve().parents[1]
RECIPE_BUNDLE_FILES = tuple(sorted((
    "conan/recipes/orm-cxx/all/conanfile.py",
    "conan/recipes/orm-cxx/all/test_package/BackendCompileContracts.cmake",
    "conan/recipes/orm-cxx/all/test_package/BackendExpectations.hpp.in",
    "conan/recipes/orm-cxx/all/test_package/CMakeLists.txt",
    "conan/recipes/orm-cxx/all/test_package/CheckBuild.cmake",
    "conan/recipes/orm-cxx/all/test_package/ConnectionConfig.hpp",
    "conan/recipes/orm-cxx/all/test_package/conanfile.py",
    "conan/recipes/orm-cxx/all/test_package/test_package.cpp",
    "conan/recipes/orm-cxx/all/test_package/test_reflection.cpp",
    "conan/recipes/orm-cxx/all/conandata.yml",
    "conan/recipes/orm-cxx/config.yml",
    "vcpkg/orm-cxx/portfile.cmake",
    "vcpkg/orm-cxx/usage",
    "vcpkg/orm-cxx/vcpkg.json",
)))
# Keep this allowlist additive so updated submit scripts can read older releases.
RECIPE_BUNDLE_ALLOWED_FILES = frozenset(RECIPE_BUNDLE_FILES)
REQUIRED_RECIPE_BUNDLE_FILES = frozenset((
    "conan/recipes/orm-cxx/all/conanfile.py",
    "conan/recipes/orm-cxx/all/conandata.yml",
    "conan/recipes/orm-cxx/config.yml",
    "vcpkg/orm-cxx/portfile.cmake",
    "vcpkg/orm-cxx/usage",
    "vcpkg/orm-cxx/vcpkg.json",
))


def read_version(root=ROOT):
    version = (root / "VERSION.txt").read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", version):
        raise ValueError("VERSION.txt must contain a stable major.minor.patch version")
    return version


def write_json(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8", newline="\n")


def create_archive(root, archive, version):
    # The distribution deliberately excludes submodules: managers supply SOCI
    # and database client libraries. Normalize metadata and text line endings
    # so checked-out CRLF files produce the same release bytes as an LF checkout.
    entries = [root / name for name in (
        "CMakeLists.txt", "VERSION.txt", "LICENSE", "THIRD_PARTY_NOTICES.md", "README.md",
        "scripts/export_llvm_coverage.py"
    )]
    entries.extend(p for p in (root / "externals" / "nlohmann_json").rglob("*") if p.is_file())
    for directory in ("cmake", "include", "modules", "src"):
        entries.extend(p for p in (root / directory).rglob("*") if p.is_file())
    archive.parent.mkdir(parents=True, exist_ok=True)
    with archive.open("wb") as raw, gzip.GzipFile(filename="", fileobj=raw, mode="wb", mtime=0) as gz:
        with tarfile.open(fileobj=gz, mode="w", format=tarfile.PAX_FORMAT) as tar:
            for path in sorted(entries, key=lambda item: item.relative_to(root).as_posix()):
                name = f"orm-cxx-{version}/{path.relative_to(root).as_posix()}"
                contents = path.read_bytes().replace(b"\r\n", b"\n")
                info = tarfile.TarInfo(name)
                info.size = len(contents)
                info.uid = info.gid = info.mtime = 0
                info.uname = info.gname = ""
                info.mode = 0o644
                tar.addfile(info, io.BytesIO(contents))


def create_recipe_bundle(output, version):
    expected = set(RECIPE_BUNDLE_FILES)
    actual = {
        path.relative_to(output).as_posix()
        for directory in (output / "vcpkg", output / "conan")
        for path in directory.rglob("*") if path.is_file()
    }
    if actual != expected:
        raise ValueError("Staged recipes do not match the reviewed recipe file set")
    archive = output / f"orm-cxx-{version}-recipes.zip"
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_STORED) as bundle:
        for name in RECIPE_BUNDLE_FILES:
            info = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            info.create_system = 3
            info.compress_type = zipfile.ZIP_STORED
            info.external_attr = (stat.S_IFREG | 0o644) << 16
            info.flag_bits = 0
            contents = (output / name).read_bytes().replace(b"\r\n", b"\n")
            bundle.writestr(info, contents)
    return archive


def read_recipe_bundle(archive):
    try:
        with zipfile.ZipFile(archive) as bundle:
            files = {}
            seen = set()
            for info in bundle.infolist():
                name = info.orig_filename
                path = PurePosixPath(name)
                if (name != info.filename or "\x00" in name or "\\" in name
                        or path.is_absolute() or not path.parts
                        or any(part in ("", ".", "..") for part in path.parts)
                        or ":" in path.parts[0] or name not in RECIPE_BUNDLE_ALLOWED_FILES):
                    raise ValueError(f"Unsafe recipe bundle entry: {name!r}")
                if name in seen:
                    raise ValueError(f"Duplicate recipe bundle entry: {name}")
                seen.add(name)
                mode = info.external_attr >> 16
                if (info.is_dir() or stat.S_IFMT(mode) not in (0, stat.S_IFREG)
                        or info.flag_bits & 1 or info.compress_type != zipfile.ZIP_STORED):
                    raise ValueError(f"Recipe bundle entry is not a plain file: {name}")
                contents = bundle.read(info)
                if b"\x00" in contents:
                    raise ValueError(f"Recipe bundle entry is not plain text: {name}")
                try:
                    contents.decode("utf-8")
                except UnicodeDecodeError as error:
                    raise ValueError(f"Recipe bundle entry is not UTF-8 text: {name}") from error
                files[name] = contents
            if not REQUIRED_RECIPE_BUNDLE_FILES.issubset(seen):
                raise ValueError("Recipe bundle is missing required reviewed recipe files")
            return files
    except (OSError, zipfile.BadZipFile) as error:
        raise ValueError("Invalid recipe bundle ZIP") from error


def validate_distribution(distribution, metadata, expected_repository=None, expected_commit=None):
    if not isinstance(metadata, dict):
        raise ValueError("release.json must contain an object")
    version = metadata.get("version")
    version_pattern = r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
    if not isinstance(version, str) or not re.fullmatch(version_pattern, version):
        raise ValueError("release.json has an invalid version")
    tag = f"v{version}"
    repository = metadata.get("repository")
    if not isinstance(repository, str) or not re.fullmatch(
            r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repository):
        raise ValueError("release.json has an invalid repository")
    commit = metadata.get("commit")
    if not isinstance(commit, str) or not re.fullmatch(r"[0-9a-f]{40,64}", commit):
        raise ValueError("release.json has an invalid commit SHA")
    if metadata.get("tag") != tag:
        raise ValueError("release.json tag does not match its version")
    if expected_repository is not None and repository != expected_repository:
        raise ValueError("Release repository does not match the expected repository")
    if expected_commit is not None and commit != expected_commit:
        raise ValueError("Release commit does not match the expected workflow SHA")

    archive_name = f"orm-cxx-{version}.tar.gz"
    recipes_name = f"orm-cxx-{version}-recipes.zip"
    if metadata.get("archive") != archive_name or metadata.get("recipes_archive") != recipes_name:
        raise ValueError("release.json has unexpected release asset names")
    if metadata.get("url") != f"https://github.com/{repository}/releases/download/{tag}/{archive_name}":
        raise ValueError("release.json has an unexpected source URL")
    for key, length in (("sha256", 64), ("sha512", 128), ("recipes_sha256", 64)):
        value = metadata.get(key)
        if not isinstance(value, str) or not re.fullmatch(rf"[0-9a-f]{{{length}}}", value):
            raise ValueError(f"release.json has an invalid {key}")

    checksums = {}
    for name, checksum_key in ((archive_name, "sha256"), (recipes_name, "recipes_sha256")):
        try:
            contents = (distribution / name).read_bytes()
        except OSError as error:
            raise ValueError(f"Release asset is missing: {name}") from error
        if hashlib.sha256(contents).hexdigest() != metadata[checksum_key]:
            raise ValueError(f"Release asset {name} does not match its SHA256 checksum")
        checksums[name] = metadata[checksum_key]
    archive_bytes = (distribution / archive_name).read_bytes()
    if hashlib.sha512(archive_bytes).hexdigest() != metadata["sha512"]:
        raise ValueError(f"Release asset {archive_name} does not match its SHA512 checksum")
    recipes = read_recipe_bundle(distribution / recipes_name)
    manifest = json.loads(recipes["vcpkg/orm-cxx/vcpkg.json"])
    portfile = recipes["vcpkg/orm-cxx/portfile.cmake"].decode("utf-8")
    if (manifest.get("version") != version or metadata["url"] not in portfile
            or metadata["sha512"] not in portfile or "@ORM_CXX_" in portfile):
        raise ValueError("Bundled vcpkg recipe does not match release.json")
    conandata = json.loads(recipes["conan/recipes/orm-cxx/all/conandata.yml"])
    if conandata.get("sources") != {version: {
            "url": metadata["url"], "sha256": metadata["sha256"]
    }}:
        raise ValueError("Bundled Conan recipe does not match release.json")
    config = json.loads(recipes["conan/recipes/orm-cxx/config.yml"])
    if config.get("versions") != {version: {"folder": "all"}}:
        raise ValueError("Bundled Conan version config does not match release.json")
    expected_sums = "".join(f"{checksums[name]}  {name}\n" for name in sorted(checksums))
    try:
        sums = (distribution / "SHA256SUMS").read_text(encoding="utf-8")
    except OSError as error:
        raise ValueError("Release asset is missing: SHA256SUMS") from error
    if sums != expected_sums:
        raise ValueError("SHA256SUMS does not match the release assets")
    return distribution / archive_name


def extract_recipe_bundle(distribution, metadata, destination):
    validate_distribution(distribution, metadata)
    files = read_recipe_bundle(distribution / metadata["recipes_archive"])
    destination.mkdir(parents=True, exist_ok=False)
    for name, contents in files.items():
        path = destination / Path(*PurePosixPath(name).parts)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(contents)
    return destination


def stage_recipes(root, output, metadata, source_url=None):
    url = source_url or metadata["url"]
    port = output / "vcpkg" / "orm-cxx"
    port.mkdir(parents=True, exist_ok=True)
    template = root / "packaging" / "vcpkg" / "orm-cxx"
    manifest = json.loads((template / "vcpkg.json").read_text(encoding="utf-8"))
    manifest["version"] = metadata["version"]
    write_json(port / "vcpkg.json", manifest)
    text = (template / "portfile.cmake.in").read_text(encoding="utf-8")
    text = text.replace("@ORM_CXX_SOURCE_URL@", url)
    text = text.replace("@ORM_CXX_SOURCE_SHA512@", metadata["sha512"])
    (port / "portfile.cmake").write_text(text, encoding="utf-8", newline="\n")
    shutil.copyfile(template / "usage", port / "usage")
    recipe = output / "conan" / "recipes" / "orm-cxx"
    shutil.copytree(root / "packaging" / "conan", recipe / "all", dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("__pycache__", "build", "CMakeUserPresets.json"))
    # JSON is a YAML subset, and safely quotes URLs and version keys.
    write_json(recipe / "all" / "conandata.yml", {"sources": {
        metadata["version"]: {"url": url, "sha256": metadata["sha256"]}
    }})
    write_json(recipe / "config.yml", {"versions": {metadata["version"]: {"folder": "all"}}})


def prepare(output, repository="wsekta/orm-cxx", root=ROOT):
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repository):
        raise ValueError("Invalid GitHub owner/repository")
    version = read_version(root)
    archive = output / f"orm-cxx-{version}.tar.gz"
    create_archive(root, archive, version)
    data = archive.read_bytes()
    metadata = {
        "version": version,
        "tag": f"v{version}",
        "commit": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip(),
        "repository": repository,
        "archive": archive.name,
        "url": f"https://github.com/{repository}/releases/download/v{version}/{archive.name}",
        "sha256": hashlib.sha256(data).hexdigest(),
        "sha512": hashlib.sha512(data).hexdigest(),
    }
    stage_recipes(root, output, metadata)
    recipes = create_recipe_bundle(output, version)
    metadata["recipes_archive"] = recipes.name
    metadata["recipes_sha256"] = hashlib.sha256(recipes.read_bytes()).hexdigest()
    write_json(output / "release.json", metadata)
    assets = {archive.name: metadata["sha256"], recipes.name: metadata["recipes_sha256"]}
    sums = "".join(f"{assets[name]}  {name}\n" for name in sorted(assets))
    (output / "SHA256SUMS").write_text(sums, encoding="utf-8", newline="\n")
    return metadata


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "build" / "distribution")
    parser.add_argument("--repository", default=os.environ.get("GITHUB_REPOSITORY", "wsekta/orm-cxx"))
    args = parser.parse_args()
    metadata = prepare(args.output.resolve(), args.repository)
    print(json.dumps(metadata, indent=2))
    if os.environ.get("GITHUB_OUTPUT"):
        with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
            output.write(f"version={metadata['version']}\ntag={metadata['tag']}\n")


if __name__ == "__main__":
    main()
