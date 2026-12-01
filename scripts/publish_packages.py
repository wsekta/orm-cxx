"""Publish immutable release assets, then propose recipes to central catalogs.

Requires GitHub CLI authentication. Never uploads binaries to ConanCenter:
its maintainers build and publish accepted recipes using their infrastructure.
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time

import yaml
from prepare_packages import extract_recipe_bundle, validate_distribution


def run(*args, cwd=None, env=None):
    return subprocess.check_output(list(map(str, args)), cwd=cwd, env=env, text=True).strip()


def gh_api(endpoint, payload=None, allow_not_found=False):
    command = ["gh", "api", endpoint, "--include"]
    if payload is not None:
        command += ["--method", "POST", "--input", "-"]
    result = subprocess.run(command, input=json.dumps(payload) if payload is not None else None,
                            text=True, capture_output=True)
    response = result.stdout.replace("\r\n", "\n")
    headers, separator, body = response.partition("\n\n")
    status = re.match(r"HTTP/\S+\s+(\d{3})(?:\s|$)", headers)
    if status and int(status[1]) == 404 and allow_not_found:
        return None
    result.check_returncode()
    if not separator or not status:
        raise ValueError("GitHub API response is missing HTTP status headers")
    if not 200 <= int(status[1]) < 300:
        raise subprocess.CalledProcessError(
            1, command, output=result.stdout, stderr=result.stderr
        )
    return json.loads(body) if body.strip() else None


def resolve_tag_commit(repository, tag, required=True):
    refs = gh_api(f"repos/{repository}/git/matching-refs/tags/{tag}")
    matching = [ref for ref in refs if ref.get("ref") == f"refs/tags/{tag}"]
    if not matching:
        if required:
            raise ValueError(f"Published tag {tag} does not exist in {repository}")
        return None
    if len(matching) != 1:
        raise ValueError(f"GitHub returned duplicate refs for tag {tag}")
    obj = matching[0].get("object", {})
    seen = set()
    while obj.get("type") == "tag":
        sha = obj.get("sha")
        if not isinstance(sha, str) or sha in seen:
            raise ValueError(f"GitHub returned an invalid annotated tag chain for {tag}")
        seen.add(sha)
        tag_object = gh_api(f"repos/{repository}/git/tags/{sha}")
        obj = tag_object.get("object", {})
    commit = obj.get("sha")
    if obj.get("type") != "commit" or not isinstance(commit, str) \
            or not re.fullmatch(r"[0-9a-f]{40,64}", commit):
        raise ValueError(f"GitHub returned an invalid commit for tag {tag}")
    return commit


def submission_identity():
    user = gh_api("user")
    login = user.get("login") if isinstance(user, dict) else None
    if not isinstance(login, str) or login.casefold() != "wsekta":
        raise ValueError(f"Package submissions require wsekta, authenticated as {login}")
    if type(user.get("id")) is not int or user["id"] <= 0:
        raise ValueError("GitHub returned an invalid submission account id")
    return user


def configure_submission_identity(checkout, user):
    run("git", "config", "user.name", user["login"], cwd=checkout)
    run("git", "config", "user.email",
        f"{user['id']}+{user['login']}@users.noreply.github.com", cwd=checkout)


def validate_submission_configuration(manager, conan_issue=None):
    if manager not in ("vcpkg", "conan"):
        raise ValueError("Choose either vcpkg or conan")
    user = submission_identity()
    if manager == "conan":
        issue_number = validate_conan_issue(conan_issue)
        issue = gh_api(f"repos/conan-io/conan-center-index/issues/{issue_number}")
        if "pull_request" in issue or "orm-cxx" not in issue.get("title", "").casefold():
            raise ValueError("CONANCENTER_ISSUE must identify an orm-cxx issue in ConanCenter")
    return user


def release_asset_names(version):
    return (f"orm-cxx-{version}.tar.gz", f"orm-cxx-{version}-recipes.zip",
            "SHA256SUMS", "release.json")


def find_release(repository, tag):
    endpoint = f"repos/{repository}/releases?per_page=100"
    try:
        pages = json.loads(run("gh", "api", endpoint, "--paginate", "--slurp"))
    except json.JSONDecodeError as error:
        raise ValueError("GitHub returned invalid paginated release data") from error
    if not isinstance(pages, list):
        raise ValueError("GitHub returned invalid paginated release data")
    if all(isinstance(release, dict) for release in pages):
        releases = pages
    elif all(isinstance(page, list) for page in pages):
        releases = [release for page in pages for release in page]
    else:
        raise ValueError("GitHub returned invalid paginated release data")
    if any(not isinstance(release, dict) for release in releases):
        raise ValueError("GitHub returned invalid paginated release data")
    matches = [release for release in releases if release.get("tag_name") == tag]
    if len(matches) > 1:
        raise ValueError(f"GitHub returned multiple releases for tag {tag}")
    return matches[0] if matches else None


def release_by_tag_or_list(repository, tag):
    state = gh_api(f"repos/{repository}/releases/tags/{tag}", allow_not_found=True)
    return state if state is not None else find_release(repository, tag)


def release_after_write(repository, tag):
    for attempt in range(4):
        state = release_by_tag_or_list(repository, tag)
        if state is not None:
            return state
        if attempt < 3:
            time.sleep(0.25)
    return None


def validate_remote_release(state, tag, required, draft):
    if (not isinstance(state, dict) or state.get("tag_name") != tag
            or type(state.get("draft")) is not bool or state["draft"] is not draft):
        raise ValueError(f"GitHub did not return the expected release state for {tag}")
    assets = state.get("assets")
    if not isinstance(assets, list) or any(not isinstance(asset, dict) for asset in assets):
        raise ValueError(f"Release {tag} returned invalid assets")
    names = [asset.get("name") for asset in assets]
    if (any(not isinstance(name, str) for name in names)
            or len(names) != len(set(names)) or set(names) != set(required)):
        raise ValueError(f"Release {tag} does not contain exactly the required assets")
    return state


def release_notes(metadata):
    return (
        f"# orm-cxx {metadata['version']}\n\n"
        "A C++20 object-relational mapper with compile-time aggregate reflection.\n\n"
        "## Features\n\n"
        "- SQLite, PostgreSQL, MySQL and MariaDB adapters with a shared portability contract.\n"
        "- Closed schemas, typed model mappings, and reflection for up to 128 fields.\n"
        "- CRUD, transactions, generated integer keys, nullable fields, projections, "
        "and aggregate queries.\n"
        "- One-to-one, one-to-many, and many-to-many relations, batched collection "
        "loading, and collection predicates.\n"
        "- Named modules `orm` and `orm.reflection` with compiled CMake targets.\n\n"
        "## Installation and requirements\n\n"
        "Requires C++20, CMake 3.31+, Ninja 1.11+, and GCC 15+, Clang 18+, or MSVC 19.50+. "
        "The vcpkg and Conan recipes install SOCI and the enabled database client "
        "dependencies automatically. PostgreSQL applications need a running server.\n\n"
        f"[Package installation and backend options](https://github.com/"
        f"{metadata['repository']}/blob/{metadata['tag']}/docs/packaging.md).\n\n"
        "Submissions to microsoft/vcpkg and ConanCenter are independent and started manually "
        "after release publication. Central installation becomes available after their review and acceptance; "
        "the GitHub release alone does not make the package available in those catalogs.\n\n"
        "## Source verification\n\n"
        f"Commit: `{metadata['commit']}`.\n\n"
        f"SHA256 for `{metadata['archive']}`: `{metadata['sha256']}`.\n\n"
        f"SHA256 for `{metadata['recipes_archive']}`: `{metadata['recipes_sha256']}`. "
        "The release includes SHA256SUMS and release.json with source provenance.\n"
    )


def fetch_published_release(distribution, tag, repository, expected_commit=None):
    if not isinstance(tag, str) or not re.fullmatch(
            r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", tag):
        raise ValueError("Invalid release tag")
    if not isinstance(repository, str) or not re.fullmatch(
            r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repository):
        raise ValueError("Invalid GitHub repository")
    distribution = Path(distribution)
    if distribution.exists():
        if distribution.is_symlink() or not distribution.is_dir() or any(distribution.iterdir()):
            raise ValueError("Release asset destination must be an empty directory")
    else:
        distribution.mkdir(parents=True)
    version = tag[1:]
    required = release_asset_names(version)
    state = gh_api(f"repos/{repository}/releases/tags/{tag}")
    validate_remote_release(state, tag, required, draft=False)
    commit = resolve_tag_commit(repository, tag)
    if expected_commit is not None and commit != expected_commit:
        raise ValueError(f"Published tag {tag} does not match the expected workflow SHA")
    for name in required:
        run("gh", "release", "download", tag, "--repo", repository,
            "--pattern", name, "--dir", distribution)
        if not (distribution / name).is_file():
            raise ValueError(f"Published release asset {name} was not downloaded")
    try:
        metadata = json.loads((distribution / "release.json").read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise ValueError("Published release.json is missing or invalid") from error
    if not isinstance(metadata, dict) or metadata.get("tag") != tag:
        raise ValueError("Published release metadata has a different tag")
    validate_distribution(distribution, metadata, expected_repository=repository,
                          expected_commit=commit)
    return distribution


def verify_published_release(distribution, metadata, expected_repository):
    validate_distribution(distribution, metadata, expected_repository=expected_repository)
    tag, version = metadata["tag"], metadata["version"]
    required = release_asset_names(version)
    state = gh_api(f"repos/{expected_repository}/releases/tags/{tag}")
    validate_remote_release(state, tag, required, draft=False)
    if resolve_tag_commit(expected_repository, tag) != metadata["commit"]:
        raise ValueError(f"Published tag {tag} does not match release.json commit")
    for name in required:
        with tempfile.TemporaryDirectory() as temporary:
            run("gh", "release", "download", tag, "--repo", expected_repository,
                "--pattern", name, "--dir", temporary)
            asset = Path(temporary) / name
            if not asset.is_file() or asset.read_bytes() != (distribution / name).read_bytes():
                raise ValueError(f"Local release asset {name} differs from the published release")


def release(distribution, metadata, expected_repository=None, expected_commit=None):
    expected_repository = expected_repository or os.environ.get("GITHUB_REPOSITORY")
    expected_commit = expected_commit or os.environ.get("GITHUB_SHA")
    if expected_repository is None or expected_commit is None:
        raise ValueError("Release publication requires GITHUB_REPOSITORY and GITHUB_SHA")
    archive = validate_distribution(
        distribution, metadata, expected_repository=expected_repository,
        expected_commit=expected_commit,
    )
    repo, tag = metadata["repository"], metadata["tag"]
    recipes = distribution / metadata["recipes_archive"]
    required = release_asset_names(metadata["version"])

    # A draft is invisible to the by-tag endpoint. Find its exact tag in the
    # paginated release list before deciding that this version is new.
    state = release_by_tag_or_list(repo, tag)
    names = []
    if state is not None:
        if (not isinstance(state, dict) or state.get("tag_name") != tag
                or type(state.get("draft")) is not bool):
            raise ValueError("GitHub returned an invalid release for the requested tag")
        assets = state.get("assets")
        if not isinstance(assets, list) or any(not isinstance(asset, dict) for asset in assets):
            raise ValueError(f"Release {tag} returned invalid assets")
        names = [asset.get("name") for asset in assets]
        if (any(not isinstance(name, str) for name in names)
                or len(names) != len(set(names)) or set(names) - set(required)):
            raise ValueError("Release has duplicate or unexpected assets; refusing to modify it")

    # Annotated tags must resolve to the exact source commit that the matrix
    # tested. An existing release with a missing tag is inconsistent and must
    # never be repaired by silently recreating its reference.
    commit = resolve_tag_commit(repo, tag, required=False)
    if commit is not None and commit != metadata["commit"]:
        raise ValueError(f"{tag} already points to another commit; increase VERSION.txt")
    if state is not None and commit is None:
        raise ValueError(f"Release {tag} exists but its Git tag is missing")

    changed = state is None
    if state is not None:
        for name in names:
            with tempfile.TemporaryDirectory() as temporary:
                run("gh", "release", "download", tag, "--repo", repo,
                    "--pattern", name, "--dir", temporary)
                existing = Path(temporary) / name
                if not existing.is_file() or existing.read_bytes() != (distribution / name).read_bytes():
                    raise ValueError(f"Existing release asset {name} differs; increase VERSION.txt")
        missing = [name for name in required if name not in names]
        if missing and not state["draft"]:
            raise ValueError(f"Published release lacks {missing[0]}; refusing to change it")
        for name in missing:
            run("gh", "release", "upload", tag, distribution / name, "--repo", repo)
        changed = bool(missing)
    else:
        if commit is None:
            gh_api(f"repos/{repo}/git/refs", {
                "ref": f"refs/tags/{tag}", "sha": metadata["commit"]
            })
        notes = distribution / "release-notes.md"
        notes.write_text(release_notes(metadata), encoding="utf-8")
        try:
            run("gh", "release", "create", tag, archive, recipes,
                distribution / "SHA256SUMS", distribution / "release.json",
                "--repo", repo, "--verify-tag", "--draft",
                "--title", f"orm-cxx {metadata['version']}", "--notes-file", notes)
        except subprocess.CalledProcessError:
            state = release_after_write(repo, tag)
            if state is None:
                raise
            if (not isinstance(state, dict) or state.get("tag_name") != tag
                    or type(state.get("draft")) is not bool or not state["draft"]):
                raise ValueError(
                    f"GitHub did not return the expected draft release for {tag}; "
                    "inspect the remote state, then rerun release to resume"
                )
            assets = state.get("assets")
            if not isinstance(assets, list) or any(not isinstance(asset, dict) for asset in assets):
                raise ValueError(
                    f"Release {tag} returned invalid assets; inspect the remote state, "
                    "then rerun release to resume"
                )
            names = [asset.get("name") for asset in assets]
            if (any(not isinstance(name, str) for name in names)
                    or len(names) != len(set(names)) or set(names) - set(required)):
                raise ValueError(
                    "Release has duplicate or unexpected assets; refusing to modify it; "
                    "inspect the remote state, then rerun release to resume"
                )
            for name in names:
                with tempfile.TemporaryDirectory() as temporary:
                    run("gh", "release", "download", tag, "--repo", repo,
                        "--pattern", name, "--dir", temporary)
                    existing = Path(temporary) / name
                    if not existing.is_file() or existing.read_bytes() != (distribution / name).read_bytes():
                        raise ValueError(f"Existing release asset {name} differs; increase VERSION.txt")
            for name in required:
                if name not in names:
                    try:
                        run("gh", "release", "upload", tag, distribution / name, "--repo", repo)
                    except subprocess.CalledProcessError as error:
                        raise ValueError(
                            f"Could not finish draft {tag}; rerun release to resume"
                        ) from error
            changed = True

    # Read the exact release back before publication. This lookup falls back
    # to the release list when GitHub hides drafts from the by-tag endpoint.
    if changed:
        state = release_after_write(repo, tag)
        if state is None:
            raise ValueError(f"Release {tag} was not visible after writing; rerun release to resume")
    validate_remote_release(state, tag, required, draft=True if changed else state["draft"])
    if changed:
        for name in required:
            with tempfile.TemporaryDirectory() as temporary:
                run("gh", "release", "download", tag, "--repo", repo,
                    "--pattern", name, "--dir", temporary)
                remote = Path(temporary) / name
                if not remote.is_file() or remote.read_bytes() != (distribution / name).read_bytes():
                    raise ValueError(f"Release asset {name} differs; increase VERSION.txt")
    if state["draft"]:
        run("gh", "release", "edit", tag, "--repo", repo, "--draft=false")

    published = gh_api(f"repos/{repo}/releases/tags/{tag}")
    validate_remote_release(published, tag, required, draft=False)
    if resolve_tag_commit(repo, tag) != metadata["commit"]:
        raise ValueError(f"Published tag {tag} no longer points to the tested commit")
    print(f"Published https://github.com/{repo}/releases/tag/{tag}")


def merge_versions(destination, source):
    old = yaml.safe_load(destination.read_text(encoding="utf-8")) if destination.exists() else {}
    new = yaml.safe_load(source.read_text(encoding="utf-8"))
    old = old or {}
    for section, entries in new.items():
        target = old.setdefault(section, {})
        for version, value in entries.items():
            if version in target and target[version] != value:
                raise ValueError(f"Refusing to replace existing {section}/{version} in {destination}")
            target[version] = value
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(yaml.safe_dump(old, sort_keys=False), encoding="utf-8")


def commit_changes(checkout, message, user=None):
    run("git", "add", "--all", cwd=checkout)
    if run("git", "diff", "--cached", "--name-only", cwd=checkout):
        identity_env = None
        if user is not None:
            identity_env = os.environ.copy()
            for role in ("AUTHOR", "COMMITTER"):
                identity_env[f"GIT_{role}_NAME"] = user["login"]
                identity_env[f"GIT_{role}_EMAIL"] = (
                    f"{user['id']}+{user['login']}@users.noreply.github.com"
                )
        run("git", "commit", "-m", message, cwd=checkout, env=identity_env)


def vcpkg_already_published(checkout, version):
    history = checkout / "versions/o-/orm-cxx.json"
    if history.exists():
        for entry in json.loads(history.read_text(encoding="utf-8"))["versions"]:
            if any(entry.get(key) == version for key in ("version", "version-semver", "version-string")):
                return True
    manifest = checkout / "ports/orm-cxx/vcpkg.json"
    if manifest.exists():
        data = json.loads(manifest.read_text(encoding="utf-8"))
        current = data.get("version", data.get("version-semver", data.get("version-string")))
        if current == version:
            return True
        if current and tuple(map(int, current.split("."))) > tuple(map(int, version.split("."))):
            raise ValueError(f"Refusing to downgrade central orm-cxx from {current} to {version}")
    return False


def validate_conan_issue(issue):
    if not isinstance(issue, str) or not re.fullmatch(r"[1-9][0-9]*", issue):
        raise ValueError("Set CONANCENTER_ISSUE to the positive number of the related ConanCenter issue")
    return issue


def existing_submission(upstream, owner, branch):
    prs = gh_api(f"repos/{upstream}/pulls?head={owner}:{branch}&state=all")
    if not prs:
        return False
    pull_request = prs[0]
    print(pull_request["html_url"])
    if pull_request["state"] != "open" and not pull_request.get("merged_at"):
        raise ValueError("Previous submission was closed without merging; maintainer action is required")
    return True


def submission_body(manager, metadata, conan_issue=None):
    details = (
        f"Upstream release: https://github.com/{metadata['repository']}/releases/tag/{metadata['tag']}\n\n"
        "A static C++20 library with four independently selected database adapters, all disabled by default. "
        "The package manager supplies SOCI and the enabled database client dependencies. "
        "The source distribution contains no vendored dependency submodules.\n\n"
        "The upstream Packages workflow checks all 16 backend subsets for this manager "
        "on Linux and Windows. Installed consumers verify selected providers, disabled-provider "
        "compile failures and the standalone reflection target. Linux consumers run CRUD, "
        "projections and migrations against every selected database.\n\n"
        f"Validated source commit: `{metadata['commit']}`.\n\n"
        f"SHA256: `{metadata['sha256']}`.\n\n"
    )
    if manager == "conan":
        issue = validate_conan_issue(conan_issue)
        return (
            f"### Summary\n\nNew recipe: **orm-cxx/{metadata['version']}**\n\n"
            "#### Motivation\n\nMake orm-cxx available through ConanCenter with "
            "package-manager-provided dependencies.\n\n#### Details\n\n" + details
            + "- [x] Read the contributing guidelines.\n"
            "- [x] Checked for duplicate submissions before opening this PR.\n"
            "- [ ] Tested locally with at least one configuration using a recent Conan version.\n\n"
            "The recipe was validated in the upstream CI configurations listed above; "
            "the local-testing checkbox is left for a maintainer to confirm separately.\n\n"
            f"Fixes #{issue}\n"
        )
    return (
        f"Add orm-cxx {metadata['version']}, a C++20 object-relational mapper.\n\n" + details
        + "### New port checklist\n\n"
        "- [ ] Changes comply with the [maintainer guide]"
        "(https://learn.microsoft.com/en-us/vcpkg/contributing/maintainer-guide).\n"
        "- [ ] The packaged project is mature and ready for broad sharing with vcpkg users.\n"
        "  - [ ] Has a release at least 6 months old or 6 months of demonstrated public development.\n"
        "  - [ ] Is an official component of something else meeting that criterion.\n"
        "  - [ ] Some other reason (please explain).\n"
        "- [ ] The packaged project shows strong association with the chosen port name.\n"
        "  - [ ] The project is in Repology.\n"
        "  - [ ] The project is among the first web search results, with a screenshot attached.\n"
        "  - [ ] The port name follows the Owner-Project form.\n"
        "- [x] Optional dependencies of the build are controlled by the port.\n"
        "- [x] The versioning scheme matches upstream.\n"
        "- [x] The license declaration and installed copyright files match upstream.\n"
        "- [x] Sources come from the authoritative upstream release.\n"
        "- [x] Usage text is brief and accurate.\n"
        "- [x] The version database was generated with x-add-version.\n"
        "- [x] Exactly one version is added in the modified versions file.\n\n"
        "The upstream repository was created on 2023-12-14 and its public commit "
        "history starts on that date. The port name matches the upstream repository "
        "and documented CMake package name, orm-cxx. The naming and maturity "
        "checkboxes remain open for evidence and review. This first tagged release follows "
        "the existing development history and includes compiler, backend, and package "
        "validation.\n"
    )


def submit(distribution, metadata, manager, work, conan_issue=None):
    expected_repository = os.environ.get("GITHUB_REPOSITORY")
    if expected_repository is None and isinstance(metadata, dict):
        expected_repository = metadata.get("repository")
    validate_distribution(distribution, metadata, expected_repository=expected_repository)
    user = validate_submission_configuration(manager, conan_issue)
    verify_published_release(distribution, metadata, expected_repository)
    upstream = "microsoft/vcpkg" if manager == "vcpkg" else "conan-io/conan-center-index"
    repo_name = upstream.split("/")[1]
    owner = user["login"]
    fork = f"{owner}/{repo_name}"
    checkout = work / manager
    recipes = work / "verified-recipes"
    if checkout.exists() or recipes.exists():
        raise ValueError(f"Use a fresh submission work directory: {work}")
    work.mkdir(parents=True, exist_ok=True)
    extract_recipe_bundle(distribution, metadata, recipes)
    # GitHub's standard GITHUB_TOKEN cannot create forks or cross-repository PRs.
    # This job is deliberately authenticated using PACKAGE_REGISTRY_TOKEN.
    fork_data = gh_api(f"repos/{upstream}/forks", {"default_branch_only": True})
    if fork_data["full_name"].lower() != fork.lower():
        raise ValueError("GitHub returned an unexpected fork owner")
    for attempt in range(30):
        try:
            fork_info = gh_api(f"repos/{fork}")
            if fork_info.get("parent", {}).get("full_name", "").lower() != upstream.lower():
                raise ValueError(f"{fork} is not a fork of {upstream}")
            break
        except subprocess.CalledProcessError:
            if attempt == 29:
                raise
            time.sleep(2)
    default_branch = gh_api(f"repos/{upstream}")["default_branch"]
    run("git", "clone", "--depth", "1", "https://github.com/" + upstream + ".git", checkout)
    configure_submission_identity(checkout, user)
    version = metadata["version"]
    if manager == "vcpkg":
        if vcpkg_already_published(checkout, version):
            print(f"orm-cxx {version} is already in {upstream}")
            return
    else:
        central = checkout / "recipes/orm-cxx/config.yml"
        if central.exists() and version in yaml.safe_load(central.read_text()).get("versions", {}):
            print(f"orm-cxx {version} is already in {upstream}")
            return
    branch = f"orm-cxx-{version}"
    # An existing PR may contain reviewer-requested edits. Its branch is never
    # overwritten by a retry of this immutable release.
    if existing_submission(upstream, owner, branch):
        return
    run("git", "remote", "add", "fork", f"https://github.com/{fork}.git", cwd=checkout)
    run("gh", "auth", "setup-git")
    refs = run("git", "ls-remote", "--heads", "fork", branch, cwd=checkout)
    if refs:
        run("git", "fetch", "--depth", "1", "fork", branch, cwd=checkout)
        run("git", "checkout", "-b", branch, "FETCH_HEAD", cwd=checkout)
    else:
        run("git", "checkout", "-b", branch, cwd=checkout)

    if manager == "vcpkg":
        shutil.copytree(recipes / "vcpkg/orm-cxx", checkout / "ports/orm-cxx", dirs_exist_ok=True)
        run("bash", "bootstrap-vcpkg.sh", "-disableMetrics", cwd=checkout)
        executable = checkout / "vcpkg"
        run(executable, "format-manifest", checkout / "ports/orm-cxx/vcpkg.json", cwd=checkout)
        commit_changes(checkout, f"[orm-cxx] Add version {version}", user)
        run(executable, "x-add-version", "orm-cxx", "--overwrite-version", cwd=checkout)
        commit_changes(checkout, f"[orm-cxx] Update version database for {version}", user)
    else:
        source = recipes / "conan/recipes/orm-cxx"
        destination = checkout / "recipes/orm-cxx"
        merge_versions(destination / "config.yml", source / "config.yml")
        merge_versions(destination / "all/conandata.yml", source / "all/conandata.yml")
        for path in (source / "all").rglob("*"):
            if path.is_file() and path.name != "conandata.yml":
                target = destination / "all" / path.relative_to(source / "all")
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, target)
        commit_changes(checkout, f"orm-cxx/{version}: add release", user)
    # Ordinary push only: retries never force-push over review changes.
    run("git", "push", "fork", f"HEAD:refs/heads/{branch}", cwd=checkout)
    if existing_submission(upstream, owner, branch):
        return
    body = work / f"{manager}-body.md"
    body.write_text(submission_body(manager, metadata, conan_issue), encoding="utf-8")
    print(run("gh", "pr", "create", "--repo", upstream, "--base", default_branch,
              "--head", f"{owner}:{branch}", "--title", f"[orm-cxx] Add {version}", "--body-file", body))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("fetch", "release", "vcpkg", "conan"))
    parser.add_argument("--distribution", type=Path)
    parser.add_argument("--work", type=Path, default=Path("build/submissions"))
    parser.add_argument("--conan-issue")
    args = parser.parse_args()
    if args.distribution is None:
        parser.error("--distribution is required for fetch, release, and catalog submissions")
    distribution = args.distribution.resolve()
    if args.action == "fetch":
        fetch_published_release(distribution, os.environ.get("RELEASE_TAG"),
                                os.environ.get("GITHUB_REPOSITORY"),
                                os.environ.get("EXPECTED_RELEASE_COMMIT") or None)
        return
    metadata = json.loads((distribution / "release.json").read_text(encoding="utf-8"))
    if args.action == "release":
        repository = os.environ.get("GITHUB_REPOSITORY")
        commit = os.environ.get("GITHUB_SHA")
        if repository is None or commit is None:
            raise ValueError("Release publication requires GITHUB_REPOSITORY and GITHUB_SHA")
        release(distribution, metadata, repository, commit)
        return
    conan_issue = args.conan_issue
    if args.action == "conan" and conan_issue is None:
        conan_issue = os.environ.get("CONANCENTER_ISSUE")
    submit(distribution, metadata, args.action, args.work.resolve(), conan_issue)


if __name__ == "__main__":
    main()
