"""Build the SQL Server transport probe against packaged SOCI with ODBC."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
PROBE = ROOT / "tests/prototypes/sqlserver-odbc"
SOCI_VERSION = "4.1.4"


def run(*command, cwd=None, env=None):
    arguments = list(map(str, command))
    print("+", subprocess.list2cmdline(arguments), flush=True)
    subprocess.run(arguments, check=True, cwd=cwd, env=env)


def conan_options(build):
    conan = (sys.executable, "-m", "conans.conan")
    env = {**os.environ, "CONAN_HOME": str(build / "conan-home")}
    generators = build / "conan-generators"
    run(*conan, "profile", "detect", "--force", cwd=build, env=env)
    run(
        *conan, "install", f"--requires=soci/{SOCI_VERSION}", "--remote=conancenter",
        "--build=missing", "--generator=CMakeDeps", "--generator=CMakeToolchain",
        f"--output-folder={generators}", "-s", "compiler.cppstd=20", "-s", "build_type=Release",
        "-o", "soci/*:with_odbc=True", "-o", "soci/*:shared=False",
        "-c", "tools.cmake.cmaketoolchain:generator=Ninja", "-c", "tools.build:jobs=2",
        cwd=build, env=env,
    )
    return [f"-DCMAKE_TOOLCHAIN_FILE={generators / 'conan_toolchain.cmake'}"], generators


def vcpkg_options(root, triplet, build):
    baseline = json.loads((ROOT / "vcpkg.json").read_text(encoding="utf-8"))["builtin-baseline"]
    revision = subprocess.check_output(["git", "-C", str(root), "rev-parse", "HEAD"], text=True).strip()
    if revision != baseline or not (root / "ports/soci/vcpkg.json").is_file():
        raise ValueError(f"Initialize the vcpkg submodule at {baseline} before running this check")
    if os.name == "nt" and os.environ.get("VSINSTALLDIR"):
        os.environ.setdefault("VCPKG_VISUAL_STUDIO_PATH", os.environ["VSINSTALLDIR"].rstrip("\\/"))

    manifest = build / "vcpkg-manifest"
    manifest.mkdir(exist_ok=True)
    (manifest / "vcpkg.json").write_text(json.dumps({
        "name": "orm-cxx-sqlserver-odbc-probe",
        "version-string": "0",
        "builtin-baseline": baseline,
        "dependencies": [{"name": "soci", "default-features": False, "features": ["odbc"]}],
    }, indent=2) + "\n", encoding="utf-8")
    options = [
        f"-DCMAKE_TOOLCHAIN_FILE={root / 'scripts/buildsystems/vcpkg.cmake'}",
        f"-DVCPKG_MANIFEST_DIR={manifest}", f"-DVCPKG_TARGET_TRIPLET={triplet}",
        "-DVCPKG_INSTALL_OPTIONS=--enforce-port-checks",
    ]
    if os.name == "nt" and triplet.endswith("-static"):
        options.append("-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>")
    return options, build / "consumer/vcpkg_installed" / triplet


def check_package_source(build, package_root):
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line.startswith("SOCI_DIR:PATH="):
            package = Path(line.split("=", 1)[1]).resolve()
            if package.is_dir() and package.is_relative_to(package_root.resolve()):
                print(f"Using SOCI CMake configuration from {package}", flush=True)
                return
            break
    raise ValueError(f"CMake did not select SOCI from the requested package tree {package_root}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manager", choices=("conan", "vcpkg"), required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--vcpkg-root", type=Path, default=ROOT / "externals/vcpkg")
    parser.add_argument("--triplet", default="x64-windows-static" if os.name == "nt" else "x64-linux")
    parser.add_argument("--build-only", action="store_true", help="Skip the live SQL Server test")
    args = parser.parse_args()
    build = args.build_dir.resolve()
    build.mkdir(parents=True, exist_ok=True)
    try:
        if args.manager == "conan":
            options, package_root = conan_options(build)
        else:
            options, package_root = vcpkg_options(args.vcpkg_root.resolve(), args.triplet, build)
        consumer = build / "consumer"
        run("cmake", "-S", PROBE, "-B", consumer, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            "-DSQLSERVER_PROBE_USE_SYSTEM_SOCI=ON", *options)
        check_package_source(consumer, package_root)
        run("cmake", "--build", consumer, "--parallel", 2)
        if not args.build_only:
            run("ctest", "--test-dir", consumer, "--no-tests=error", "--verbose",
                "-R", "^sqlserver-odbc-probe$")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{args.manager} SOCI {SOCI_VERSION} ODBC feasibility check failed: {error}\n")


if __name__ == "__main__":
    main()
