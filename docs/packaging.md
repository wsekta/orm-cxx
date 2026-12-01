# Package managers and releases

For a first working application without central catalog availability, start with
the [SQLite quickstart](quickstart.md). This guide separates consumer installation
from [maintainer publishing](#maintainer-setup-and-publishing).

`VERSION.txt` is the release version shared by CMake, vcpkg, and Conan. The current
version is `0.6.0`; use a stable `major.minor.patch` value and increase it before
publishing changed sources. The library currently ships as a static library.

The **Packages** workflow validates packages on `main`, pull requests, and
`release`. A push or manual run on `release` publishes a GitHub source release
after every package-manager matrix test passes. Catalog submissions are
independent and manual: the **Submit packages** workflow takes one published tag
and one catalog per run. Their maintainers review requests; their infrastructure
makes an accepted package available in the central catalog. An upstream GitHub
release or a successful submission does **not** mean the package is already
available there. Until the requests are accepted, the central installation
examples below will not resolve `orm-cxx`.

No private registry or Conan remote is required. SOCI and enabled database client
libraries and fmt are dependencies of the package and are installed by the manager.
The minimum SOCI version is 4.1.4, including MySQL TLS mode support. The pinned
vcpkg baseline supplies SOCI 4.1.4 and Oracle `libmysql` 8.0.46; the Conan recipe
uses SOCI 4.1.4 and its Oracle `libmysqlclient` dependency.
Consumers require GCC 15+, Clang 18+, or MSVC 19.50+, CMake 3.31+, Ninja 1.11+, and the selected package manager. Standard-library headers
are included normally; header units and `import std` are not required.
On a minimal Linux host, vcpkg also needs ordinary host tools `pkg-config`,
`bison`, `flex` and `perl`; the Packages workflow installs them. No manual SOCI
or selected-client development-package installation is needed.
Building the vcpkg Oracle client on Debian/Ubuntu also needs the system RPC
and terminal development headers from `libtirpc-dev` and `libncurses-dev`
when MySQL or MariaDB is selected.
SQLite works in process; PostgreSQL, MySQL and MariaDB need a database server
to connect to (the package supplies the client library, not a running server).

## Verify a published release

The **Test release installation** workflow runs after publication on Windows
with vcpkg and MSVC and on Linux with Conan and Clang 18. Both jobs build a
standalone SQLite application against the installed package and check its CRUD
output with CTest. To repeat the check in GitHub Actions, dispatch **Test
release installation** with the published tag.

To run the same check locally, clone the published tag into a fresh checkout
and install the Python tools. Run the fetch command with an authenticated
GitHub CLI. It verifies the tag, commit, and assets before installation.

On Windows, use the Visual Studio 2026 Developer PowerShell:

```powershell
git clone --branch v0.6.0 https://github.com/wsekta/orm-cxx.git orm-cxx-release
cd orm-cxx-release
python -m pip install -r tools/requirements-packaging.txt cmake==3.31.6
$env:GITHUB_REPOSITORY = 'wsekta/orm-cxx'
$env:RELEASE_TAG = 'v0.6.0'
python scripts/publish_packages.py fetch --distribution build/release-assets
git submodule update --init externals/vcpkg
./externals/vcpkg/bootstrap-vcpkg.bat -disableMetrics
python scripts/check_release_install.py --tag $env:RELEASE_TAG --manager vcpkg --distribution build/release-assets
```

On Ubuntu 24.04 with `clang-18`, `clang-tools-18`, `g++-14` and `python3-venv` installed:

```sh
git clone --branch v0.6.0 https://github.com/wsekta/orm-cxx.git orm-cxx-release
cd orm-cxx-release
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r tools/requirements-packaging.txt cmake==3.31.6
export GITHUB_REPOSITORY=wsekta/orm-cxx RELEASE_TAG=v0.6.0
python scripts/publish_packages.py fetch --distribution build/release-assets
CC=clang-18 CXX=clang++-18 python scripts/check_release_install.py --tag "$RELEASE_TAG" --manager conan --distribution build/release-assets
```

The script uses the published recipes and builds the quickstart in a fresh
temporary project. A passing run reports the release tag, commit, compiler,
package manager, and CTest result.

## Consume from vcpkg after acceptance

Add an `orm-cxx` dependency to the application's `vcpkg.json`:

```json
{
  "dependencies": ["orm-cxx"]
}
```

This selects core-only. Backend features are independent and default to disabled:
`sqlite`, `postgresql`, `mysql` and `mariadb`. For example,
`{"name": "orm-cxx", "features": ["mysql", "mariadb"]}` enables those two
providers with one shared SOCI MySQL driver and Oracle client. Select all four
features to enable every adapter. Pin a `builtin-baseline` containing the
accepted port for reproducible builds.

```cmake
cmake_minimum_required(VERSION 3.31)
project(application LANGUAGES CXX)
find_package(orm-cxx CONFIG REQUIRED)
add_executable(application main.cpp)
target_link_libraries(application PRIVATE orm-cxx::orm-cxx)
```

```sh
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=/path/to/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build
```

The port always builds the `orm-cxx` static library. `x64-windows` is supported
and uses the dynamic Microsoft CRT selected by that triplet. Select
`x64-windows-static` when the application and its dependencies must use the
static Microsoft CRT:

```powershell
vcpkg install --triplet x64-windows-static
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=C:\path\to\vcpkg\scripts\buildsystems\vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows-static
```

On Linux the default `x64-linux` triplet is suitable.

The imported target propagates C++20, module source file sets, import metadata,
and transitive linkage. Applications write `import orm;`; the module exposes the
enabled backends as `orm::config::sqliteBackendEnabled` and
`orm::config::postgresqlBackendEnabled`, `orm::config::mysqlBackendEnabled`
and `orm::config::mariadbBackendEnabled`. No compiler macro definitions are exported.
`find_package(orm-cxx-reflection CONFIG REQUIRED)` exposes the compiled
`orm-cxx::reflection` target for `import orm.reflection;` without SOCI dependencies.

## Consume from ConanCenter after acceptance

Use Conan 2 and a `conanfile.txt`:

```ini
[requires]
orm-cxx/0.6.0

[generators]
CMakeDeps
CMakeToolchain
```

```sh
conan profile detect
conan install . --output-folder=build --build=missing -s compiler.cppstd=20 -s build_type=Release
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Use the same `find_package(orm-cxx)` and target as above. Conan preserves the
library's native CMake configs; CMakeDeps supplies the dependency configs and
skips generating an orm-cxx replacement. The native config also exposes
`orm-cxx::reflection`.
Conan options are `with_sqlite3`, `with_postgresql`, `with_mysql` and
`with_mariadb`; all default to `False`. Pass `-o orm-cxx/*:with_mysql=True`, for
example, to `conan install`. MySQL and MariaDB share one SOCI `with_mysql`
dependency and Oracle `libmysqlclient`. ConanCenter supplies available binaries;
`--build=missing` builds configurations without a matching binary.

## Maintainer setup and publishing

1. Authenticate GitHub CLI as **`wsekta`**, preserving SSH for Git operations:

   ```sh
   gh auth login --hostname github.com --git-protocol ssh --web --skip-ssh-key
   gh api user --jq .login
   ```

   The second command must print `wsekta`. Add the repository Actions secret
   **`PACKAGE_REGISTRY_TOKEN`**, containing a classic GitHub personal access token
   created by `wsekta`, with **`public_repo`** scope and a **30-day expiry**.
   It is used only by the manually dispatched catalog submission step. It must
   allow forking the public catalogs, pushing recipe branches to its forks, and
   opening upstream PRs. Use the GitHub secret input panel to store its value.
   The source release uses the repository's ordinary `GITHUB_TOKEN`; that token
   cannot perform cross-repository submissions. The script creates the forks
   automatically. Do not put tokens in files, recipes, workflow inputs, or commit
   messages.
2. Before the first ConanCenter submission, `wsekta` must personally review and
   sign the [ConanCenter Index CLA](https://cla-assistant.io/conan-io/conan-center-index).
   The vcpkg submission may also request the
   [Microsoft CLA](https://github.com/microsoft/vcpkg/blob/master/CONTRIBUTING.md#legal)
   after opening its PR; the account holder must review and sign it.
   Open or identify the ConanCenter issue for the new package, then set the
   repository Actions variable **`CONANCENTER_ISSUE`** to its positive numeric
   identifier. This must identify an existing issue in
   `conan-io/conan-center-index`, not a pull request. The pipeline adds
   `Fixes #<issue>` to the ConanCenter PR. Update the variable when a later release
   needs a different related issue. CLA acceptance and token creation require
   the account holder's interaction.
3. Give GitHub Actions permission to write repository contents (the release job
   requests `contents: write`). Branch protection rules and organization token
   policies may require an administrator's configuration.
4. Use `VERSION.txt` as the sole release version. The current module API
   uses `0.6.0`; increase the minor version for incompatible changes while on `0.x`. For a later release,
   increase it before preparing changed sources. Review the changes on `main`
   and wait for all its checks. Create `release` from that exact reviewed SHA,
   or fast-forward the existing branch to it. For example, for the **first**
   release only, substitute the approved commit SHA:

   ```sh
   git push origin <reviewed-sha>:refs/heads/release
   ```

5. The `Packages` workflow prepares the source archive and recipes once, uploads
   the checked `package-distribution` artifact once, and passes those same bytes
   through every existing Linux and Windows matrix test. Only a push or manual
   dispatch on `release` can run the release job, which depends on `prepare` and
   the entire test matrix. Before any remote write, it checks that `release.json`
   names the current workflow repository and `GITHUB_SHA`. It then creates or
   resumes tag `v<version>` and a draft release using the job's `GITHUB_TOKEN`
   with `contents: write`. The published release contains four assets: the source
   archive, `orm-cxx-<version>-recipes.zip`, `SHA256SUMS`, and provenance metadata
   `release.json`. The recipe ZIP is built from the staged recipes, has
   reproducible bytes, and its SHA256 is recorded in both metadata and checksums.
   Existing draft assets are compared byte-for-byte before missing assets are
   added; the complete draft is checked again before publication.
6. To submit a catalog, dispatch **Submit packages** from `main`, enter the
   published tag, and choose exactly one catalog. Its read-only fetch step uses
   `GITHUB_TOKEN` to download the named assets from the release in this repository.
   It checks the release tag and resolved commit, repository, source URL, archive
   and recipe hashes, `SHA256SUMS`, and the reviewed recipe contents. It does not
   use an Actions artifact from an earlier run. The separate submission step alone
   receives `PACKAGE_REGISTRY_TOKEN` and requires the authenticated identity to be
   `wsekta`. Conan submissions also require `CONANCENTER_ISSUE` to identify a real
   orm-cxx issue in ConanCenter; vcpkg submissions do not read or validate that
   variable. Each catalog can be retried independently for the same version.
   Submissions reuse open version-specific PRs, never retarget an existing
   version, and never force-push. vcpkg version database entries are generated
   with `x-add-version`; Conan `config.yml` and `conandata.yml` retain existing
   versions. No binary is uploaded directly to ConanCenter; it builds its own.

Release jobs only run for the `release` branch. PR builds receive no publication
credentials. Published tags, commits, and source assets are immutable: the script
requires the exact tested commit and bytes, and refuses a conflicting tag or hash.
Pushes are never forced, open PRs are reused, and a closed unmerged submission
requires maintainer action. Increase `VERSION.txt` when changing published sources.
If a network failure interrupts an unpublished draft, rerunning completes missing
assets after checking the assets already present. A missing or invalid
`PACKAGE_REGISTRY_TOKEN` stops only the selected catalog submission; it does not
block source release validation or publication.

### Retry without changing the release

For a configuration or transient failure, correct the configuration and rerun
failed jobs for the same release run and SHA. A manual workflow dispatch on
`release` is also safe while the branch still points to that SHA.

If a submission fails, rerun **Submit packages** from `main` with the same tag
and only the affected catalog. If the submission script needs fixing, commit the
fix on `main` and dispatch again; the workflow downloads and verifies the
original published release assets with the updated script. Each catalog and
version has its own concurrency group, and an open PR is reused without changing
its branch.

For a local retry, authenticate GitHub CLI as `wsekta`, fetch the published
release into an empty directory, then submit that same directory with a fresh
work path:

```sh
GITHUB_REPOSITORY=wsekta/orm-cxx RELEASE_TAG=v0.6.0 \
  python scripts/publish_packages.py fetch --distribution build/retry-assets
python scripts/publish_packages.py vcpkg --distribution build/retry-assets \
  --work build/retry-vcpkg-0.6.0
python scripts/publish_packages.py conan --distribution build/retry-assets \
  --work build/retry-conan-0.6.0 --conan-issue <issue-number>
```

The fetch verifies the current published tag, commit, metadata, source archive,
recipe bundle, and checksums. Do not run `prepare_packages.py` to reconstruct a
published version, move its tag, or run the release workflow from a moved
`release` branch with the same version. A conflict in immutable sources must be
resolved before proceeding.

## Local package verification

Install the packaging tools into a Python virtual environment:

```sh
python -m pip install -r tools/requirements-packaging.txt
python -m unittest discover -s tests/packaging -v
python scripts/prepare_packages.py
python scripts/check_packages.py --manager conan --backends core
git submodule update --init externals/vcpkg
./externals/vcpkg/bootstrap-vcpkg.sh -disableMetrics
python scripts/check_packages.py --manager vcpkg --backends core
```

On Windows, run in a Visual Studio developer shell and bootstrap with
`externals\vcpkg\bootstrap-vcpkg.bat`. The default validation triplet is
`x64-windows-static` on Windows and `x64-linux` on Linux. `x64-windows` is also
supported and produces a static `orm-cxx` library with the triplet's dynamic CRT;
use `x64-windows-static` when validating a fully static CRT configuration.
`--backends` accepts `core`, `all`, and any canonical plus-separated subset
of `sqlite`, `postgresql`, `mysql` and `mariadb`, such as `mysql+mariadb`.
The default is `core`; CI checks all 16 independent subsets. Use a separate `--work` directory for each
concurrent invocation. The Conan check defaults `CONAN_HOME` to
`build/conan-home` and detects a profile there. To use an existing profile, pass
`--conan-profile=PROFILE`. `--conan-setting` and `--conan-conf` are repeatable
overrides (for example, `--conan-setting=compiler.version=195` when multiple
Visual Studio versions are installed). Use
`--conan-conf=tools.microsoft.msbuild:vs_version=18` to select Visual Studio 2026
explicitly. The vcpkg check follows the active developer shell's Visual Studio
installation; an explicit `VCPKG_VISUAL_STUDIO_PATH` overrides that selection.
Explicit `CONAN_HOME` values are honored.

The scripts generate an archive containing only this project's library sources
and metadata, normalizing CRLF to LF so its bytes and checksums are stable across
Windows and Linux checkouts. A temporary loopback HTTP server supplies that same archive to the
actual recipes, including their checksum verification. Consumers build without
the source tree or bundled dependency submodules. Every configuration builds
typed `Query`, `Update`, and `ProjectionQuery` expressions. Consumer targets enable strict warnings and
warnings-as-errors privately; those flags are not exported to applications.
MSVC consumers inherit only the suppression of SOCI DLL/STL diagnostics C4251
and C4275, which MSVC otherwise re-emits at module import sites despite external
header warning suppression.
Consumers verify the four generated configuration flags, exact registry
membership and compile failures for disabled provider types. Linux package CI
starts real PostgreSQL, MySQL and MariaDB services and requires CRUD, projection
and migration smoke tests for every selected provider. SQLite uses an in-memory
database. Local live server checks use typed `ORM_CXX_<BACKEND>_TEST_*` fields; set
`ORM_CXX_REQUIRE_PACKAGE_DATABASE_TESTS=1` to require a successful live smoke
for every selected adapter.
Both managers check all 16 subsets on Linux and Windows. Windows vcpkg also
checks SQLite and all four backends with the dynamic CRT triplet.
Templates under `packaging/` become the prepared versioned recipes and
`orm-cxx-<version>-recipes.zip` under `build/distribution`. Package checks read
recipes from that ZIP, verify its hash and source URL/checksums, then change only
the source URL to the loopback server; they preserve the recipe archive hashes.

## Native CMake installation

Package recipes set `ORM_CXX_USE_SYSTEM_SOCI=ON`, disable developer tests and
examples, then use `cmake --install`. An existing SOCI CMake package is required
in this mode. Installed configs provide `orm-cxx::orm-cxx` and
`orm-cxx::reflection`; full-library components are `core`, `reflection`,
`sqlite3`, `postgresql`, `mysql` and `mariadb`. Requesting a disabled backend as a required CMake
component fails at configuration time. Compatibility is limited to the same
minor release series while the library is at version `0.x`.

Packages install `.cppm` interface sources under `share/orm-cxx/modules` and
CMake export metadata alongside their native configs. CMake generates BMIs in
the consumer's build tree using that consumer's compiler. The package does not
ship prebuilt BMIs as a portable API, and the static libraries still require a
compatible compiler, standard library, CRT, and ABI configuration. Use the same
C++20 standard and build type for package creation and consumption.

Both modules are the sole public API; public ORM headers are not installed.
The normal repository/submodule build uses the same module targets.

References: [GitHub CLI authentication](https://cli.github.com/manual/gh_auth_login),
[GitHub token scopes](https://docs.github.com/en/apps/oauth-apps/building-oauth-apps/scopes-for-oauth-apps),
[vcpkg central submissions](https://learn.microsoft.com/en-us/vcpkg/get_started/get-started-adding-to-registry),
[ConanCenter contribution guide](https://github.com/conan-io/conan-center-index/blob/master/CONTRIBUTING.md).
