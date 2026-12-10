"""Install verified release recipes and run the standalone SQLite quickstart."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from prepare_packages import ROOT, extract_recipe_bundle, validate_distribution, write_json


def run(*command, cwd=None):
    print("+", " ".join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), cwd=cwd, check=True)


def installed_quickstart(manager, recipes, version, workspace, vcpkg_root, *, installed_dir=None,
                         conan_profile_options=()):
    project = workspace / "app"
    build = workspace / "build"
    shutil.copytree(ROOT / "tests/release_consumer", project)
    for name in ("main.cpp", "expected.txt"):
        shutil.copyfile(ROOT / "examples/quickstart" / name, project / name)
    if manager == "conan":
        conan = [sys.executable, "-m", "conans.conan"]
        run(*conan, "export", recipes / "conan/recipes/orm-cxx/all", "--version", version)
        generators = workspace / "generators"
        run(*conan, "install", "--requires", f"orm-cxx/{version}", "--build=missing",
            "-s", "compiler.cppstd=20", "-s", "build_type=Release",
            "-o", "orm-cxx/*:with_sqlite3=True", "-g", "CMakeDeps", "-g", "CMakeToolchain",
            "-c", "tools.cmake.cmaketoolchain:generator=Ninja", "-of", generators,
            *conan_profile_options, cwd=project)
        options = [f"-DCMAKE_TOOLCHAIN_FILE={generators}/conan_toolchain.cmake"]
    else:
        baseline = subprocess.check_output(["git", "-C", vcpkg_root, "rev-parse", "HEAD"], text=True).strip()
        write_json(project / "vcpkg.json", {"builtin-baseline": baseline, "dependencies": [{
            "name": "orm-cxx", "default-features": False, "features": ["sqlite"]
        }]})
        options = [f"-DCMAKE_TOOLCHAIN_FILE={vcpkg_root}/scripts/buildsystems/vcpkg.cmake",
                   f"-DVCPKG_OVERLAY_PORTS={recipes}/vcpkg", "-DVCPKG_TARGET_TRIPLET=x64-windows-static",
                   "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>"]
        if installed_dir:
            options.append(f"-DVCPKG_INSTALLED_DIR={installed_dir}")
    run("cmake", "-S", project, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", *options)
    run("cmake", "--build", build, "--parallel", "2")
    run("ctest", "--test-dir", build, "-C", "Release", "--no-tests=error", "--output-on-failure")
    return (build / "compiler.txt").read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--distribution", type=Path, required=True, help="Assets from publish_packages.py fetch")
    parser.add_argument("--manager", choices=("conan", "vcpkg"), required=True)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--expected-commit", default=os.environ.get("EXPECTED_RELEASE_COMMIT") or None)
    parser.add_argument("--vcpkg-root", type=Path, default=ROOT / "externals/vcpkg")
    args = parser.parse_args()
    metadata = json.loads((args.distribution / "release.json").read_text(encoding="utf-8"))
    repository = os.environ.get("GITHUB_REPOSITORY", "wsekta/orm-cxx")
    validate_distribution(args.distribution, metadata, repository, args.expected_commit)
    if metadata["tag"] != args.tag:
        raise ValueError("Downloaded release does not match the requested tag")
    with tempfile.TemporaryDirectory() as temporary:
        workspace = Path(temporary).resolve()
        recipes = extract_recipe_bundle(args.distribution, metadata, workspace / "recipes")
        if args.manager == "conan":
            os.environ["CONAN_HOME"] = str(workspace / "conan-home")
            run(sys.executable, "-m", "conans.conan", "profile", "detect")
        else:
            os.environ["VCPKG_BINARY_SOURCES"] = "clear"
            downloads = workspace / "downloads"
            downloads.mkdir()
            os.environ["VCPKG_DOWNLOADS"] = str(downloads)
            if os.environ.get("VSINSTALLDIR"):
                os.environ["VCPKG_VISUAL_STUDIO_PATH"] = os.environ["VSINSTALLDIR"].rstrip("\\/")
        compiler = installed_quickstart(args.manager, recipes, metadata["version"], workspace,
                                        args.vcpkg_root.resolve())
    url = f"https://github.com/{repository}/releases/tag/{args.tag}"
    result = f"[{args.tag}]({url}) at `{metadata['commit']}` | {args.manager} | {compiler} | SQLite CTest passed"
    print(result)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
            print(result, file=summary)


if __name__ == "__main__":
    main()
