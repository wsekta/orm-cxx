"""Release safety and source/recipe integrity checks; no network or credentials."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import warnings
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import prepare_packages as prepare
import publish_packages as publish
import check_packages as check


class PackageReleaseTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)
        commit = subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=prepare.ROOT, text=True
        ).strip()
        environment = patch.dict(os.environ, {
            "GITHUB_REPOSITORY": "wsekta/orm-cxx", "GITHUB_SHA": commit
        })
        environment.start()
        self.addCleanup(environment.stop)

    def test_version_rejects_tag_or_shell_input(self):
        for value in ("v1.2.3", "1.2", "01.2.3", "1.2.3; echo unsafe", "1.2.3\n4.5.6"):
            with self.subTest(value=value):
                (self.directory / "VERSION.txt").write_text(value)
                with self.assertRaises(ValueError):
                    prepare.read_version(self.directory)

    def test_sources_are_reproducible_and_contain_no_submodules(self):
        first = self.directory / "first.tar.gz"
        second = self.directory / "second.tar.gz"
        prepare.create_archive(prepare.ROOT, first, "0.1.0")
        prepare.create_archive(prepare.ROOT, second, "0.1.0")
        self.assertEqual(first.read_bytes(), second.read_bytes())
        with tarfile.open(first) as archive:
            names = archive.getnames()
        self.assertIn("orm-cxx-0.1.0/modules/orm.cppm", names)
        self.assertIn("orm-cxx-0.1.0/modules/orm.reflection.cppm", names)
        for interface in (prepare.ROOT / "modules").rglob("*.cppm"):
            self.assertIn("orm-cxx-0.1.0/" + interface.relative_to(prepare.ROOT).as_posix(), names)
        self.assertIn("orm-cxx-0.1.0/scripts/export_llvm_coverage.py", names)
        self.assertIn("orm-cxx-0.1.0/VERSION.txt", names)
        self.assertEqual({name for name in names if "/externals/" in name}, {
            "orm-cxx-0.1.0/externals/nlohmann_json/nlohmann/json.hpp",
            "orm-cxx-0.1.0/externals/nlohmann_json/LICENSE.MIT",
        })
        self.assertFalse(any("/.git/" in name for name in names))
        self.assertFalse(any("/include/orm-cxx/" in name for name in names))
        self.assertFalse(any(Path(name).suffix in (".pcm", ".ifc", ".gcm") for name in names))

    def test_sources_normalize_checkout_line_endings(self):
        source = self.directory / "source"
        for directory in ("cmake", "include", "src", "modules", "scripts"):
            (source / directory).mkdir(parents=True)
        for name in ("CMakeLists.txt", "VERSION.txt", "LICENSE", "THIRD_PARTY_NOTICES.md", "README.md"):
            (source / name).write_text("line one\nline two\n", encoding="utf-8", newline="\n")
        (source / "scripts/export_llvm_coverage.py").write_text("# coverage exporter\n", encoding="utf-8")
        candidate = source / "src" / "sample.cpp"
        candidate.write_bytes(b"line one\r\nline two\r\n")
        crlf_archive = self.directory / "crlf.tar.gz"
        lf_archive = self.directory / "lf.tar.gz"
        prepare.create_archive(source, crlf_archive, "0.1.0")
        candidate.write_bytes(b"line one\nline two\n")
        prepare.create_archive(source, lf_archive, "0.1.0")
        self.assertEqual(crlf_archive.read_bytes(), lf_archive.read_bytes())
        with tarfile.open(crlf_archive) as archive:
            contents = archive.extractfile("orm-cxx-0.1.0/src/sample.cpp").read()
        self.assertEqual(contents, b"line one\nline two\n")

    def test_generated_recipes_share_version_url_and_hashes(self):
        metadata = prepare.prepare(self.directory)
        manifest = json.loads((self.directory / "vcpkg/orm-cxx/vcpkg.json").read_text())
        data = json.loads((self.directory / "conan/recipes/orm-cxx/all/conandata.yml").read_text())
        port = (self.directory / "vcpkg/orm-cxx/portfile.cmake").read_text()
        self.assertEqual(manifest["version"], metadata["version"])
        self.assertEqual(data["sources"][metadata["version"]], {
            "url": metadata["url"], "sha256": metadata["sha256"]
        })
        self.assertIn(metadata["sha512"], port)
        self.assertIn(metadata["url"], port)
        self.assertNotIn("@ORM_CXX_", port)
        prepare.validate_distribution(self.directory, metadata)
        (self.directory / metadata["archive"]).write_bytes(b"changed")
        with self.assertRaises(ValueError):
            prepare.validate_distribution(self.directory, metadata)

    def test_prepare_binds_deterministic_recipe_bundle_into_release_checksums(self):
        first = self.directory / "first"
        second = self.directory / "second"
        metadata = prepare.prepare(first)
        again = prepare.prepare(second)
        bundle_name = f"orm-cxx-{metadata['version']}-recipes.zip"
        self.assertEqual(metadata["recipes_archive"], bundle_name)
        self.assertEqual(metadata["recipes_sha256"], hashlib.sha256(
            (first / bundle_name).read_bytes()).hexdigest())
        self.assertEqual((first / bundle_name).read_bytes(), (second / bundle_name).read_bytes())
        self.assertEqual(metadata["recipes_archive"], again["recipes_archive"])
        sums_bytes = (first / "SHA256SUMS").read_bytes()
        release_json_bytes = (first / "release.json").read_bytes()
        self.assertNotIn(b"\r", sums_bytes)
        self.assertNotIn(b"\r", release_json_bytes)
        self.assertTrue(sums_bytes.endswith(b"\n"))
        self.assertTrue(release_json_bytes.endswith(b"\n"))
        sums = sums_bytes.decode("utf-8")
        self.assertIn(f"{metadata['sha256']}  {metadata['archive']}\n", sums)
        self.assertIn(f"{metadata['recipes_sha256']}  {bundle_name}\n", sums)
        with zipfile.ZipFile(first / bundle_name) as bundle:
            entries = bundle.namelist()
        self.assertIn("vcpkg/orm-cxx/portfile.cmake", entries)
        self.assertIn("conan/recipes/orm-cxx/all/conanfile.py", entries)
        self.assertEqual(entries, sorted(entries))

    def test_recipe_bundle_recipes_must_match_source_url_and_hashes(self):
        distribution = self.directory / "distribution"
        metadata = prepare.prepare(distribution)
        portfile = distribution / "vcpkg/orm-cxx/portfile.cmake"
        portfile.write_text(portfile.read_text(encoding="utf-8").replace(
            metadata["sha512"], "0" * 128), encoding="utf-8", newline="\n")
        bundle = prepare.create_recipe_bundle(distribution, metadata["version"])
        metadata["recipes_sha256"] = hashlib.sha256(bundle.read_bytes()).hexdigest()
        prepare.write_json(distribution / "release.json", metadata)
        assets = {metadata["archive"]: metadata["sha256"],
                  metadata["recipes_archive"]: metadata["recipes_sha256"]}
        (distribution / "SHA256SUMS").write_text("".join(
            f"{assets[name]}  {name}\n" for name in sorted(assets)), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "vcpkg"):
            prepare.validate_distribution(distribution, metadata)

    def test_recipe_bundle_normalizes_checkout_line_endings(self):
        distribution = self.directory / "distribution"
        metadata = prepare.prepare(distribution)
        crlf = self.directory / "crlf"
        shutil.copytree(distribution / "vcpkg", crlf / "vcpkg")
        shutil.copytree(distribution / "conan", crlf / "conan")
        recipe = crlf / "conan/recipes/orm-cxx/all/conanfile.py"
        contents = recipe.read_bytes().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
        recipe.write_bytes(contents)
        generated = prepare.create_recipe_bundle(crlf, metadata["version"])
        self.assertEqual(
            (distribution / metadata["recipes_archive"]).read_bytes(), generated.read_bytes()
        )

    def test_recipe_bundle_rejects_unsafe_duplicate_and_symlink_entries(self):
        cases = ((["../outside"], "unsafe", 0o100644),
                 (["vcpkg/orm-cxx/usage", "vcpkg/orm-cxx/usage"], "duplicate", 0o100644),
                 (["vcpkg/orm-cxx/usage"], "plain file", 0o120777))
        for names, message, mode in cases:
            path = self.directory / "invalid.zip"
            with zipfile.ZipFile(path, "w") as bundle:
                for name in names:
                    info = zipfile.ZipInfo(name)
                    info.external_attr = (mode << 16)
                    if len(names) != len(set(names)):
                        with warnings.catch_warnings():
                            warnings.filterwarnings("ignore", message="Duplicate name:.*",
                                                   category=UserWarning)
                            bundle.writestr(info, b"recipe")
                    else:
                        bundle.writestr(info, b"recipe")
            with self.subTest(names=names), self.assertRaisesRegex(ValueError, f"(?i){message}"):
                prepare.read_recipe_bundle(path)

    def test_installed_consumer_check_uses_recipe_bundle_not_stale_staging(self):
        distribution = self.directory / "distribution"
        metadata = prepare.prepare(distribution)
        stale_portfile = distribution / "vcpkg/orm-cxx/portfile.cmake"
        stale_portfile.write_text("stale recipe", encoding="utf-8")
        source_url = f"http://127.0.0.1:12345/{metadata['archive']}"
        work = self.directory / "work"
        check.stage_test_recipes(distribution, work, metadata, source_url)
        portfile = (work / "vcpkg/orm-cxx/portfile.cmake").read_text(encoding="utf-8")
        self.assertIn(source_url, portfile)
        self.assertIn(metadata["sha512"], portfile)
        self.assertNotIn("stale recipe", portfile)
        conandata = json.loads((work / "conan/recipes/orm-cxx/all/conandata.yml").read_text())
        self.assertEqual(conandata["sources"][metadata["version"]]["url"], source_url)
        self.assertEqual(
            conandata["sources"][metadata["version"]]["sha256"], metadata["sha256"]
        )

    def test_source_package_lane_has_no_catalog_configuration_or_submission_job(self):
        workflow_path = prepare.ROOT / ".github/workflows/packages.yml"
        workflow = publish.yaml.safe_load(workflow_path.read_text(encoding="utf-8"))
        self.assertNotIn("submit", workflow["jobs"])
        source = workflow_path.read_text(encoding="utf-8")
        for catalog_only in ("PACKAGE_REGISTRY_TOKEN", "CONANCENTER_ISSUE", "preflight"):
            self.assertNotIn(catalog_only, source)

    def test_version_merge_preserves_history_and_rejects_replacement(self):
        existing = self.directory / "existing.yml"
        incoming = self.directory / "incoming.yml"
        prepare.write_json(existing, {"sources": {"0.1.0": {"sha256": "old"}}})
        prepare.write_json(incoming, {"sources": {"0.2.0": {"sha256": "new"}}})
        publish.merge_versions(existing, incoming)
        merged = publish.yaml.safe_load(existing.read_text())["sources"]
        self.assertEqual(set(merged), {"0.1.0", "0.2.0"})
        before = existing.read_bytes()
        prepare.write_json(incoming, {"sources": {"0.1.0": {"sha256": "replacement"}}})
        with self.assertRaises(ValueError):
            publish.merge_versions(existing, incoming)
        self.assertEqual(before, existing.read_bytes())

    def test_release_rejects_repository_and_workflow_sha_mismatch_before_api_calls(self):
        metadata = prepare.prepare(self.directory)
        for repository, commit, message in (
                ("another/repository", metadata["commit"], "repository"),
                (metadata["repository"], "f" * 40, "workflow SHA")):
            with self.subTest(repository=repository, commit=commit), \
                    patch.object(publish, "gh_api") as api, patch.object(publish, "run") as command:
                with self.assertRaisesRegex(ValueError, message):
                    publish.release(self.directory, metadata, repository, commit)
            api.assert_not_called()
            command.assert_not_called()

    def test_invalid_missing_recipe_or_checksum_assets_fail_before_api_calls(self):
        metadata = prepare.prepare(self.directory)
        bundle = self.directory / metadata["recipes_archive"]
        original_bundle = bundle.read_bytes()
        sums = self.directory / "SHA256SUMS"
        original_sums = sums.read_bytes()
        cases = (
            ("bad bundle SHA", {**metadata, "recipes_sha256": "0" * 64}),
            ("bad archive SHA", {**metadata, "sha256": "0" * 64}),
        )
        for label, changed in cases:
            with self.subTest(label=label), patch.object(publish, "gh_api") as api, \
                    patch.object(publish, "run") as command:
                with self.assertRaises(ValueError):
                    publish.release(self.directory, changed, metadata["repository"], metadata["commit"])
            api.assert_not_called()
            command.assert_not_called()

        for label, remove in (("bundle", bundle), ("checksums", sums)):
            with self.subTest(missing=label), patch.object(publish, "gh_api") as api, \
                    patch.object(publish, "run") as command:
                removed = remove.read_bytes()
                remove.unlink()
                try:
                    with self.assertRaises(ValueError):
                        publish.release(self.directory, metadata, metadata["repository"], metadata["commit"])
                finally:
                    remove.write_bytes(removed)
            api.assert_not_called()
            command.assert_not_called()
        bundle.write_bytes(original_bundle)
        sums.write_bytes(original_sums)

    def test_release_notes_describe_catalog_submissions_as_independent_and_manual(self):
        metadata = prepare.prepare(self.directory)
        notes = publish.release_notes(metadata).casefold()
        self.assertIn("manual", notes)
        self.assertIn("independent", notes)
        self.assertNotIn("workflow submits this release", notes)

    def test_submit_workflow_is_manual_scoped_and_uses_published_release_assets(self):
        workflow_path = prepare.ROOT / ".github/workflows/submit-packages.yml"
        workflow = publish.yaml.load(workflow_path.read_text(encoding="utf-8"),
                                     Loader=publish.yaml.BaseLoader)
        inputs = workflow["on"]["workflow_dispatch"]["inputs"]
        self.assertEqual(inputs["tag"]["type"], "string")
        self.assertEqual(inputs["catalog"]["type"], "choice")
        self.assertEqual(inputs["catalog"]["options"], ["vcpkg", "conan"])
        job = workflow["jobs"]["submit"]
        self.assertEqual(job["if"], "github.ref == 'refs/heads/main'")
        self.assertEqual(job["permissions"], {"contents": "read"})
        steps = job["steps"]
        checkout = next(step for step in steps if step.get("uses") == "actions/checkout@v5")
        self.assertEqual(checkout["with"]["persist-credentials"], "false")
        self.assertFalse(any(step.get("uses", "").startswith("actions/download-artifact@")
                             for step in steps))
        fetch = next(step for step in steps if step.get("name") == "Fetch and verify published assets")
        self.assertEqual(fetch["env"]["GH_TOKEN"], "${{ github.token }}")
        submissions = [step for step in steps
                       if "PACKAGE_REGISTRY_TOKEN" in str(step.get("env", {}))]
        self.assertEqual(len(submissions), 1)
        self.assertEqual(submissions[0]["env"]["GH_TOKEN"],
                         "${{ secrets.PACKAGE_REGISTRY_TOKEN }}")
        self.assertIn('if [ -z "$GH_TOKEN" ]; then', submissions[0]["run"])
        self.assertIn("::error::Set PACKAGE_REGISTRY_TOKEN", submissions[0]["run"])
        self.assertNotIn("PACKAGE_REGISTRY_TOKEN", fetch["run"])
        self.assertTrue(all("${{ inputs." not in step.get("run", "") for step in steps))

    def test_release_workflow_reuses_one_checked_artifact(self):
        workflow_path = prepare.ROOT / ".github/workflows/packages.yml"
        workflow = publish.yaml.safe_load(workflow_path.read_text(encoding="utf-8"))
        jobs = workflow["jobs"]
        self.assertEqual(jobs["release"]["needs"], ["prepare", "test"])
        self.assertEqual(jobs["release"]["permissions"], {"contents": "write"})
        self.assertEqual(jobs["release"]["if"],
                         "github.ref == 'refs/heads/release' && (github.event_name == 'push' || github.event_name == 'workflow_dispatch')")
        self.assertEqual(sum(step.get("uses") == "actions/upload-artifact@v4"
                             for step in jobs["prepare"]["steps"]), 1)
        self.assertTrue(any(step.get("uses") == "actions/download-artifact@v4"
                            and step["with"]["name"] == "package-distribution"
                            for step in jobs["release"]["steps"]))
        self.assertFalse(any("prepare_packages.py" in step.get("run", "")
                             for step in jobs["release"]["steps"]))
        release_env = jobs["release"]["steps"][-1]["env"]
        self.assertIn("github.sha", str(release_env))
        self.assertIn("github.repository", str(release_env))

    def test_release_requires_workflow_repository_and_sha_before_api_calls(self):
        metadata = prepare.prepare(self.directory)
        with patch.dict(os.environ, {}, clear=True), \
             patch.object(publish, "gh_api") as api, patch.object(publish, "run") as command:
            with self.assertRaisesRegex(ValueError, "GITHUB_REPOSITORY and GITHUB_SHA"):
                publish.release(self.directory, metadata)
        api.assert_not_called()
        command.assert_not_called()

    def test_release_refuses_retargeting_an_existing_version(self):
        metadata = prepare.prepare(self.directory)
        ref = [{"ref": f"refs/tags/{metadata['tag']}",
                "object": {"type": "commit", "sha": "f" * 40}}]
        with patch.object(publish, "gh_api", side_effect=[None, ref]) as api, \
             patch.object(publish, "run", return_value="[]") as command:
            with self.assertRaisesRegex(ValueError, "another commit"):
                publish.release(self.directory, metadata)
        self.assertEqual(api.call_count, 2)
        command.assert_called_once_with(
            "gh", "api", f"repos/{metadata['repository']}/releases?per_page=100",
            "--paginate", "--slurp")
        self.assertTrue(all(len(call.args) == 1 for call in api.call_args_list))

    def test_release_resolves_annotated_tags_before_comparing_commits(self):
        metadata = prepare.prepare(self.directory)
        ref = [{"ref": f"refs/tags/{metadata['tag']}",
                "object": {"type": "tag", "sha": "annotated-tag"}}]
        with patch.object(publish, "gh_api", side_effect=[
            None, ref, {"object": {"type": "commit", "sha": "f" * 40}}
        ]) as api, patch.object(publish, "run", return_value="[]") as command:
            with self.assertRaisesRegex(ValueError, "another commit"):
                publish.release(self.directory, metadata)
        self.assertEqual(api.call_args_list[-1].args[0],
                         f"repos/{metadata['repository']}/git/tags/annotated-tag")
        command.assert_called_once_with(
            "gh", "api", f"repos/{metadata['repository']}/releases?per_page=100",
            "--paginate", "--slurp")

    def test_gh_api_parses_headers_and_sends_json_payloads(self):
        response = subprocess.CompletedProcess(
            ["gh", "api"], 0,
            stdout='HTTP/2.0 201 Created\r\nContent-Type: application/json\r\n\r\n{"id": 42}\n',
            stderr="",
        )
        with patch.object(publish.subprocess, "run", return_value=response) as command:
            self.assertEqual(publish.gh_api("repos/example/repo/git/refs", {"sha": "tested"}),
                             {"id": 42})
        self.assertIn("--include", command.call_args.args[0])
        self.assertIn("--method", command.call_args.args[0])
        self.assertEqual(json.loads(command.call_args.kwargs["input"]), {"sha": "tested"})

    def test_gh_api_only_treats_actual_http_404_as_missing(self):
        cases = (
            (404, 1, True),
            (404, 1, False),
            (401, 1, True),
            (403, 1, True),
            (429, 1, True),
            (500, 1, True),
            (None, 1, True),
        )
        for status, returncode, allow_missing in cases:
            with self.subTest(status=status, allow_not_found=allow_missing):
                stdout = (f'HTTP/2.0 {status}\nContent-Type: application/json\n\n'
                          '{"message": "Not Found"}') if status else ""
                result = subprocess.CompletedProcess(
                    ["gh", "api"], returncode, stdout=stdout,
                    stderr="request failed: 404 is mentioned but no HTTP response was received",
                )
                with patch.object(publish.subprocess, "run", return_value=result):
                    if status == 404 and allow_missing:
                        self.assertIsNone(publish.gh_api("repos/example/repo", allow_not_found=True))
                    else:
                        with self.assertRaises(subprocess.CalledProcessError):
                            publish.gh_api("repos/example/repo", allow_not_found=allow_missing)

    def test_release_api_errors_stop_before_tag_or_asset_mutations(self):
        metadata = prepare.prepare(self.directory)
        for status in (401, 403, 429, None):
            with self.subTest(status=status):
                stdout = f'HTTP/2.0 {status}\n\n{{"message": "Failure"}}' if status else ""
                result = subprocess.CompletedProcess(["gh", "api"], 1, stdout=stdout,
                                                     stderr="request failed")
                with patch.object(publish.subprocess, "run", return_value=result) as api, \
                     patch.object(publish, "run") as command:
                    with self.assertRaises(subprocess.CalledProcessError):
                        publish.release(self.directory, metadata)
                self.assertEqual(api.call_count, 1)
                self.assertIn(f"repos/{metadata['repository']}/releases/tags/{metadata['tag']}",
                              api.call_args.args[0])
                command.assert_not_called()

    def test_release_checksum_errors_stop_before_github_calls(self):
        metadata = prepare.prepare(self.directory)
        for algorithm in ("sha256", "sha512", "recipes_sha256"):
            with self.subTest(algorithm=algorithm), \
                 patch.object(publish, "gh_api") as api, \
                 patch.object(publish, "run") as command:
                changed = {**metadata, algorithm: "incorrect-checksum"}
                with self.assertRaisesRegex(ValueError, algorithm):
                    publish.release(self.directory, changed)
            api.assert_not_called()
            command.assert_not_called()

    def test_fetch_published_release_downloads_named_assets_and_checks_provenance(self):
        source = self.directory / "published-assets"
        metadata = prepare.prepare(source)
        destination = self.directory / "fetched-assets"
        release = self.release_state(metadata, False, self.required_release_assets(metadata))
        refs = [{"ref": f"refs/tags/{metadata['tag']}",
                 "object": {"type": "commit", "sha": metadata["commit"]}}]

        def download(*args, **kwargs):
            name = args[args.index("--pattern") + 1]
            target = Path(args[args.index("--dir") + 1]) / name
            shutil.copyfile(source / name, target)
            return ""

        with patch.object(publish, "gh_api", side_effect=[release, refs]) as api, \
             patch.object(publish, "run", side_effect=download) as command:
            fetched = publish.fetch_published_release(destination, metadata["tag"],
                                                       metadata["repository"])
        self.assertEqual(api.call_count, 2)
        self.assertEqual({path.name for path in fetched.iterdir()},
                         set(self.required_release_assets(metadata)))
        self.assertTrue(all(call.args[2] == "download" for call in command.call_args_list))

    def test_published_install_runs_after_publication_with_the_release_identity(self):
        workflows = prepare.ROOT / ".github/workflows"
        packages = publish.yaml.safe_load((workflows / "packages.yml").read_text(encoding="utf-8"))
        smoke = publish.yaml.load((workflows / "test-release-install.yml").read_text(encoding="utf-8"),
                                  Loader=publish.yaml.BaseLoader)
        job = packages["jobs"]["test-published-install"]
        self.assertEqual(job["needs"], ["prepare", "release"])
        self.assertEqual(job["uses"], "./.github/workflows/test-release-install.yml")
        self.assertEqual(job["with"]["tag"], "v${{ needs.prepare.outputs.version }}")
        self.assertEqual(job["with"]["expected-commit"], "${{ github.sha }}")
        self.assertEqual(job["permissions"], {"contents": "read"})
        self.assertIn("tag", smoke["on"]["workflow_dispatch"]["inputs"])
        self.assertEqual(smoke["jobs"]["install"]["strategy"]["matrix"]["include"], [
            {"os": "ubuntu-24.04", "manager": "conan"},
            {"os": "windows-2025-vs2026", "manager": "vcpkg"},
        ])

    def test_fetch_rejects_incomplete_release_and_corrupt_bundle(self):
        source = self.directory / "published-assets"
        metadata = prepare.prepare(source)
        refs = [{"ref": f"refs/tags/{metadata['tag']}",
                 "object": {"type": "commit", "sha": metadata["commit"]}}]
        complete = self.release_state(metadata, False, self.required_release_assets(metadata))
        incomplete = self.release_state(metadata, False, self.required_release_assets(metadata)[:-1])
        with patch.object(publish, "gh_api", return_value=incomplete), \
             patch.object(publish, "run") as command:
            with self.assertRaisesRegex(ValueError, "required assets"):
                publish.fetch_published_release(self.directory / "missing", metadata["tag"],
                                                 metadata["repository"])
        command.assert_not_called()

        def corrupt_bundle(*args, **kwargs):
            name = args[args.index("--pattern") + 1]
            target = Path(args[args.index("--dir") + 1]) / name
            shutil.copyfile(source / name, target)
            if name == metadata["recipes_archive"]:
                target.write_bytes(b"corrupt bundle")
            return ""

        with patch.object(publish, "gh_api", side_effect=[complete, refs]), \
             patch.object(publish, "run", side_effect=corrupt_bundle) as command:
            with self.assertRaisesRegex(ValueError, "SHA256"):
                publish.fetch_published_release(self.directory / "corrupt", metadata["tag"],
                                                 metadata["repository"])
        self.assertTrue(all(call.args[2] == "download" for call in command.call_args_list))

    def test_fetch_rejects_tag_at_unexpected_commit_before_downloading_assets(self):
        metadata = prepare.prepare(self.directory / "published-assets")
        release = self.release_state(metadata, False, self.required_release_assets(metadata))
        refs = [{"ref": f"refs/tags/{metadata['tag']}",
                 "object": {"type": "commit", "sha": metadata["commit"]}}]
        with patch.object(publish, "gh_api", side_effect=[release, refs]), \
             patch.object(publish, "run") as command:
            with self.assertRaisesRegex(ValueError, "expected workflow SHA"):
                publish.fetch_published_release(self.directory / "wrong-commit", metadata["tag"],
                                                metadata["repository"], "f" * 40)
        command.assert_not_called()

    def test_fetch_missing_release_fails_before_asset_downloads(self):
        missing = subprocess.CalledProcessError(1, ["gh", "api"])
        with patch.object(publish, "gh_api", side_effect=missing) as api, \
             patch.object(publish, "run") as command:
            with self.assertRaises(subprocess.CalledProcessError):
                publish.fetch_published_release(self.directory / "missing-release", "v0.6.0",
                                                 "wsekta/orm-cxx")
        api.assert_called_once_with("repos/wsekta/orm-cxx/releases/tags/v0.6.0")
        command.assert_not_called()

    def test_fetch_rejects_bad_tag_and_stale_destination_before_network_calls(self):
        with patch.object(publish, "gh_api") as api, patch.object(publish, "run") as command:
            with self.assertRaisesRegex(ValueError, "tag"):
                publish.fetch_published_release(self.directory / "bad-tag", "latest", "wsekta/orm-cxx")
        api.assert_not_called()
        command.assert_not_called()

        stale = self.directory / "stale-destination"
        stale.mkdir()
        (stale / "release.json").write_text("old", encoding="utf-8")
        with patch.object(publish, "gh_api") as api, patch.object(publish, "run") as command:
            with self.assertRaisesRegex(ValueError, "empty"):
                publish.fetch_published_release(stale, "v0.6.0", "wsekta/orm-cxx")
        api.assert_not_called()
        command.assert_not_called()

    def test_submission_rejects_invalid_bundle_before_identity_or_fork(self):
        metadata = prepare.prepare(self.directory)
        bundle = self.directory / metadata["recipes_archive"]
        bundle.write_bytes(b"not a ZIP")
        with patch.object(publish, "gh_api") as api, patch.object(publish, "run") as command:
            with self.assertRaises(ValueError):
                publish.submit(self.directory, metadata, "vcpkg",
                               self.directory / "submissions", conan_issue="invalid")
        api.assert_not_called()
        command.assert_not_called()

    def test_vcpkg_rerun_does_not_downgrade_a_newer_central_version(self):
        prepare.write_json(self.directory / "ports/orm-cxx/vcpkg.json", {"version": "0.2.0"})
        prepare.write_json(self.directory / "versions/o-/orm-cxx.json", {
            "versions": [{"version": "0.2.0"}, {"version": "0.1.0"}]
        })
        self.assertTrue(publish.vcpkg_already_published(self.directory, "0.1.0"))
        with self.assertRaisesRegex(ValueError, "downgrade"):
            publish.vcpkg_already_published(self.directory, "0.1.1")
        self.assertFalse(publish.vcpkg_already_published(self.directory, "0.3.0"))

    def test_conan_submission_requires_a_related_issue(self):
        self.assertEqual(publish.validate_conan_issue("123"), "123")
        for value in (None, "", "0", "-3", "12; git push"):
            with self.subTest(value=value):
                with self.assertRaisesRegex(ValueError, "CONANCENTER_ISSUE"):
                    publish.validate_conan_issue(value)

    def test_submission_identity_requires_expected_owner_and_positive_user_id(self):
        user = {"login": "wsekta", "id": 12345}
        with patch.object(publish, "gh_api", return_value=user) as api:
            self.assertEqual(publish.submission_identity(), user)
        api.assert_called_once_with("user")
        for invalid in ({"login": "another-user", "id": 12345},
                        *({"login": "wsekta", "id": value}
                          for value in (None, 0, -1, True, "12345"))):
            with self.subTest(user=invalid), \
                 patch.object(publish, "gh_api", return_value=invalid):
                with self.assertRaises(ValueError):
                    publish.submission_identity()

    def test_submission_rejects_another_account_before_creating_a_fork(self):
        metadata = prepare.prepare(self.directory)
        for manager in ("vcpkg", "conan"):
            with self.subTest(manager=manager), \
                 patch.object(publish, "gh_api", return_value={"login": "another-user", "id": 42}) as api, \
                 patch.object(publish, "run") as command:
                with self.assertRaises(ValueError):
                    publish.submit(self.directory, metadata, manager,
                                   self.directory / "submissions", conan_issue="123")
            api.assert_called_once_with("user")
            command.assert_not_called()
            self.assertFalse((self.directory / "submissions").exists())

    def test_vcpkg_submission_does_not_read_or_validate_the_conan_issue(self):
        user = {"login": "wsekta", "id": 12345}
        with patch.object(publish, "gh_api", return_value=user) as api:
            self.assertEqual(publish.validate_submission_configuration("vcpkg", "not-an-issue"), user)
        api.assert_called_once_with("user")

    def test_conan_submission_validates_the_actual_upstream_issue(self):
        user = {"login": "wsekta", "id": 12345}
        issue = {"number": 123, "state": "open", "title": "[request] orm-cxx/0.1.0",
                 "html_url": "https://example.test/issues/123"}
        with patch.object(publish, "gh_api", side_effect=[user, issue]) as api:
            self.assertEqual(publish.validate_submission_configuration("conan", "123"), user)
        self.assertEqual(api.call_args_list[-1].args,
                         ("repos/conan-io/conan-center-index/issues/123",))
        for invalid in ({**issue, "pull_request": {}}, {**issue, "title": "another package"}):
            with patch.object(publish, "gh_api", side_effect=[user, invalid]):
                with self.assertRaises(ValueError):
                    publish.validate_submission_configuration("conan", "123")
        with patch.object(publish, "gh_api", side_effect=[user, {**issue, "state": "closed"}]):
            self.assertEqual(publish.validate_submission_configuration("conan", "123"), user)

    def test_conan_submission_rejects_an_invalid_issue_before_remote_writes(self):
        user = {"login": "wsekta", "id": 12345}
        with patch.object(publish, "gh_api", return_value=user) as api, \
             patch.object(publish, "run") as command:
            with self.assertRaisesRegex(ValueError, "CONANCENTER_ISSUE"):
                publish.validate_submission_configuration("conan", "0")
        api.assert_called_once_with("user")
        command.assert_not_called()

    def test_submission_git_identity_matches_authenticated_account(self):
        user = {"login": "wsekta", "id": 12345}
        publish.run("git", "init", "--quiet", self.directory)
        publish.configure_submission_identity(self.directory, user)
        self.assertEqual(publish.run("git", "config", "--local", "--get", "user.name",
                                     cwd=self.directory), "wsekta")
        self.assertEqual(publish.run("git", "config", "--local", "--get", "user.email",
                                     cwd=self.directory), "12345+wsekta@users.noreply.github.com")

    def test_submission_commit_overrides_inherited_author_and_committer(self):
        user = {"login": "wsekta", "id": 12345}
        publish.run("git", "init", "--quiet", self.directory)
        publish.configure_submission_identity(self.directory, user)
        publish.run("git", "config", "commit.gpgsign", "false", cwd=self.directory)
        (self.directory / "package.txt").write_text("package change\n", encoding="utf-8")
        inherited = {"GIT_AUTHOR_NAME": "Unexpected author", "GIT_AUTHOR_EMAIL": "other@example.test",
                     "GIT_COMMITTER_NAME": "Unexpected committer",
                     "GIT_COMMITTER_EMAIL": "other@example.test"}
        with patch.dict(os.environ, inherited):
            publish.commit_changes(self.directory, "Add package", user=user)
        identity = publish.run("git", "log", "-1", "--format=%an|%ae|%cn|%ce", cwd=self.directory)
        self.assertEqual(identity,
                         "wsekta|12345+wsekta@users.noreply.github.com|"
                         "wsekta|12345+wsekta@users.noreply.github.com")

    def test_existing_submission_is_reused_without_changing_its_branch(self):
        pull_request = {"html_url": "https://example.test/pr/1", "state": "open", "merged_at": None}
        with patch.object(publish, "gh_api", return_value=[pull_request]):
            self.assertTrue(publish.existing_submission("upstream/repo", "owner", "orm-cxx-0.1.0"))
        pull_request["state"] = "closed"
        with patch.object(publish, "gh_api", return_value=[pull_request]):
            with self.assertRaisesRegex(ValueError, "closed without merging"):
                publish.existing_submission("upstream/repo", "owner", "orm-cxx-0.1.0")

    def release_state(self, metadata, draft, names):
        return {"tag_name": metadata["tag"], "draft": draft,
                "assets": [{"name": name} for name in names]}

    def required_release_assets(self, metadata):
        return (metadata["archive"], metadata["recipes_archive"], "SHA256SUMS", "release.json")

    def test_release_refuses_overwriting_published_archive(self):
        metadata = prepare.prepare(self.directory)
        ref = [{"ref": f"refs/tags/{metadata['tag']}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        state = self.release_state(metadata, False, [metadata["archive"]])
        def download(*args, **kwargs):
            destination = Path(args[args.index("--dir") + 1])
            (destination / metadata["archive"]).write_bytes(b"published-original")
            return ""
        with patch.object(publish, "gh_api", side_effect=[state, ref]), \
             patch.object(publish, "run", side_effect=download) as upload:
            with self.assertRaisesRegex(ValueError, "differs"):
                publish.release(self.directory, metadata)
            self.assertEqual(upload.call_count, 1)
            self.assertEqual(upload.call_args.args[2], "download")

    def release_download(self, *args, **kwargs):
        if args[2] == "download":
            name = args[args.index("--pattern") + 1]
            destination = Path(args[args.index("--dir") + 1])
            shutil.copyfile(self.directory / name, destination / name)
        return ""

    def test_draft_release_resumes_by_adding_only_missing_assets(self):
        metadata = prepare.prepare(self.directory)
        ref = [{"ref": f"refs/tags/{metadata['tag']}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        initial = self.release_state(metadata, True, [metadata["archive"]])
        complete = self.release_state(metadata, True, self.required_release_assets(metadata))
        published = self.release_state(metadata, False, self.required_release_assets(metadata))
        with patch.object(publish, "gh_api", side_effect=[initial, ref, complete, published, ref]) as api, \
             patch.object(publish, "run", side_effect=self.release_download) as command:
            publish.release(self.directory, metadata)
        self.assertEqual(api.call_count, 5)
        uploads = [call.args[4] for call in command.call_args_list if call.args[2] == "upload"]
        self.assertEqual(uploads, [self.directory / metadata["recipes_archive"],
                                   self.directory / "SHA256SUMS", self.directory / "release.json"])
        self.assertEqual(command.call_args.args,
                         ("gh", "release", "edit", metadata["tag"], "--repo",
                          metadata["repository"], "--draft=false"))
        self.assertEqual(sum(call.args[2] == "download" for call in command.call_args_list), 5)

    def test_draft_release_is_found_in_paginated_list_when_by_tag_returns_404(self):
        metadata = prepare.prepare(self.directory)
        tag = metadata["tag"]
        ref = [{"ref": f"refs/tags/{tag}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        required = self.required_release_assets(metadata)
        initial = self.release_state(metadata, True, [metadata["archive"]])
        complete = self.release_state(metadata, True, required)
        published = self.release_state(metadata, False, required)
        unrelated = {"tag_name": "v9.9.9", "draft": True, "assets": []}
        listing_reads = 0
        created = False
        is_published = False

        def api(endpoint, payload=None, allow_not_found=False):
            if endpoint.endswith(f"/releases/tags/{tag}"):
                if is_published:
                    return published
                if created:
                    return complete
                return None
            if endpoint.endswith(f"/git/matching-refs/tags/{tag}"):
                return ref
            self.fail(f"Unexpected GitHub API endpoint: {endpoint}")

        def command(*args, **kwargs):
            nonlocal listing_reads, created, is_published
            if args[:2] == ("gh", "api"):
                listing_reads += 1
                self.assertIn("--paginate", args)
                self.assertIn("--slurp", args)
                if listing_reads == 1:
                    return json.dumps([[unrelated], [initial | {"tag_name": tag}]])
                return json.dumps([[unrelated], [complete | {"tag_name": tag}]])
            if args[2] == "download":
                name = args[args.index("--pattern") + 1]
                destination = Path(args[args.index("--dir") + 1])
                shutil.copyfile(self.directory / name, destination / name)
            elif args[2] == "create":
                created = True
            elif args[2] == "edit":
                is_published = True
            return ""

        with patch.object(publish, "gh_api", side_effect=api), \
             patch.object(publish, "run", side_effect=command) as gh:
            publish.release(self.directory, metadata)

        self.assertEqual(listing_reads, 2)
        self.assertFalse(any(call.args[2] == "create" for call in gh.call_args_list
                             if len(call.args) > 2 and call.args[0] == "gh"))
        uploads = [call.args[4] for call in gh.call_args_list
                   if len(call.args) > 2 and call.args[0] == "gh" and call.args[2] == "upload"]
        self.assertEqual(uploads, [self.directory / metadata["recipes_archive"],
                                   self.directory / "SHA256SUMS",
                                   self.directory / "release.json"])

    def test_existing_release_with_missing_tag_fails_without_recreating_tag(self):
        metadata = prepare.prepare(self.directory)
        candidate = self.release_state(metadata, True, [metadata["archive"]])
        writes = []

        def api(endpoint, payload=None, allow_not_found=False):
            if endpoint.endswith("/releases/tags/" + metadata["tag"]):
                return None
            if endpoint.endswith("/matching-refs/tags/" + metadata["tag"]):
                return []
            if payload is not None:
                writes.append((endpoint, payload))
                return {}
            self.fail(f"Unexpected GitHub API endpoint: {endpoint}")

        with patch.object(publish, "gh_api", side_effect=api), \
             patch.object(publish, "run", return_value=json.dumps([[candidate]])) as command:
            with self.assertRaisesRegex(ValueError, "Git tag is missing"):
                publish.release(self.directory, metadata)
        self.assertEqual(writes, [])
        command.assert_called_once()

    def test_ambiguous_exact_tag_in_release_list_fails_before_tag_or_asset_writes(self):
        metadata = prepare.prepare(self.directory)
        first = self.release_state(metadata, True, [])
        second = self.release_state(metadata, False, self.required_release_assets(metadata))
        writes = []

        def api(endpoint, payload=None, allow_not_found=False):
            if endpoint.endswith("/releases/tags/" + metadata["tag"]):
                return None
            if payload is not None:
                writes.append((endpoint, payload))
                return {}
            self.fail(f"Unexpected GitHub API endpoint: {endpoint}")

        with patch.object(publish, "gh_api", side_effect=api), \
             patch.object(publish, "run", return_value=json.dumps([[first], [second]])) as command:
            with self.assertRaisesRegex(ValueError, "multiple releases"):
                publish.release(self.directory, metadata)
        self.assertEqual(writes, [])
        command.assert_called_once_with(
            "gh", "api", f"repos/{metadata['repository']}/releases?per_page=100",
            "--paginate", "--slurp")

    def test_new_release_is_re_read_and_verified_before_publication(self):
        metadata = prepare.prepare(self.directory)
        tag = metadata["tag"]
        ref = [{"ref": f"refs/tags/{tag}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        draft = self.release_state(metadata, True, self.required_release_assets(metadata))
        published = self.release_state(metadata, False, self.required_release_assets(metadata))
        by_tag_reads = 0
        created = False

        def api(endpoint, payload=None, allow_not_found=False):
            nonlocal by_tag_reads
            if endpoint.endswith(f"/releases/tags/{tag}"):
                by_tag_reads += 1
                return published if by_tag_reads == 3 else None
            if endpoint.endswith(f"/git/matching-refs/tags/{tag}"):
                return ref
            self.fail(f"Unexpected GitHub API endpoint: {endpoint}")

        def command(*args, **kwargs):
            nonlocal created
            if args[:2] == ("gh", "api"):
                if created:
                    return json.dumps([[draft]])
                return json.dumps([])
            if args[2] == "create":
                created = True
            return self.release_download(*args, **kwargs)

        with patch.object(publish, "gh_api", side_effect=api) as api_mock, \
             patch.object(publish, "run", side_effect=command) as command_mock:
            publish.release(self.directory, metadata, metadata["repository"], metadata["commit"])
        self.assertEqual(api_mock.call_count, 5)
        create = next(call for call in command_mock.call_args_list if call.args[2] == "create")
        self.assertIn(self.directory / metadata["archive"], create.args)
        self.assertIn(self.directory / metadata["recipes_archive"], create.args)
        self.assertEqual(command_mock.call_args.args[2], "edit")
        list_reads = [call for call in command_mock.call_args_list
                      if call.args[:2] == ("gh", "api")]
        self.assertEqual(len(list_reads), 2)
        reads = [call.args[0] for call in api_mock.call_args_list
                 if call.args[0].endswith("/releases/tags/" + tag)]
        self.assertEqual(len(reads), 3)

    def test_new_release_retries_delayed_exact_tag_readback(self):
        metadata = prepare.prepare(self.directory)
        tag = metadata["tag"]
        ref = [{"ref": f"refs/tags/{tag}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        draft = self.release_state(metadata, True, self.required_release_assets(metadata))
        published = self.release_state(metadata, False, self.required_release_assets(metadata))
        exact_reads = 0
        listing_reads = 0
        created = False
        published_flag = False

        def api(endpoint, payload=None, allow_not_found=False):
            nonlocal exact_reads
            if endpoint.endswith(f"/releases/tags/{tag}"):
                exact_reads += 1
                if published_flag:
                    return published
                return draft if exact_reads >= 3 else None
            if endpoint.endswith(f"/git/matching-refs/tags/{tag}"):
                return ref
            self.fail(f"Unexpected GitHub API endpoint: {endpoint}")

        def command(*args, **kwargs):
            nonlocal created, listing_reads, published_flag
            if args[:2] == ("gh", "api"):
                listing_reads += 1
                return json.dumps([[draft]] if created and listing_reads > 2 else [])
            if args[2] == "create":
                created = True
            elif args[2] == "edit":
                published_flag = True
            return self.release_download(*args, **kwargs)

        with patch.object(publish, "gh_api", side_effect=api), \
             patch.object(publish, "run", side_effect=command) as gh, \
             patch.object(publish.time, "sleep") as sleep:
            publish.release(self.directory, metadata)

        self.assertGreaterEqual(exact_reads, 4)
        sleep.assert_called_once()
        self.assertEqual(sum(call.args[2] == "create" for call in gh.call_args_list), 1)

    def test_lost_create_response_recovers_exact_draft_and_appends_missing_assets(self):
        metadata = prepare.prepare(self.directory)
        tag = metadata["tag"]
        ref = [{"ref": f"refs/tags/{tag}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        partial = self.release_state(metadata, True, [metadata["archive"]])
        complete = self.release_state(metadata, True, self.required_release_assets(metadata))
        published = self.release_state(metadata, False, self.required_release_assets(metadata))
        created = False
        upload_count = 0
        published_flag = False
        create_error = subprocess.CalledProcessError(1, ["gh", "release", "create", tag],
                                                     stderr="connection closed")

        def api(endpoint, payload=None, allow_not_found=False):
            if endpoint.endswith(f"/releases/tags/{tag}"):
                if published_flag:
                    return published
                if created:
                    return complete if upload_count == 3 else partial
                return None
            if endpoint.endswith(f"/git/matching-refs/tags/{tag}"):
                return ref
            self.fail(f"Unexpected GitHub API endpoint: {endpoint}")

        def command(*args, **kwargs):
            nonlocal created, upload_count, published_flag
            if args[:2] == ("gh", "api"):
                return json.dumps([[complete if created else partial]]) if created else json.dumps([])
            if args[2] == "create":
                created = True
                raise create_error
            if args[2] == "upload":
                upload_count += 1
            if args[2] == "edit":
                published_flag = True
            return self.release_download(*args, **kwargs)

        with patch.object(publish, "gh_api", side_effect=api), \
             patch.object(publish, "run", side_effect=command) as gh:
            publish.release(self.directory, metadata)

        self.assertEqual(sum(call.args[2] == "create" for call in gh.call_args_list), 1)
        uploads = [call.args[4] for call in gh.call_args_list if call.args[2] == "upload"]
        self.assertEqual(uploads, [self.directory / metadata["recipes_archive"],
                                   self.directory / "SHA256SUMS",
                                   self.directory / "release.json"])

    def test_lost_create_response_preserves_error_when_no_draft_is_visible(self):
        metadata = prepare.prepare(self.directory)
        tag = metadata["tag"]
        ref = [{"ref": f"refs/tags/{tag}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        create_error = subprocess.CalledProcessError(1, ["gh", "release", "create", tag])

        def api(endpoint, payload=None, allow_not_found=False):
            if endpoint.endswith(f"/releases/tags/{tag}"):
                return None
            if endpoint.endswith(f"/git/matching-refs/tags/{tag}"):
                return ref
            self.fail(f"Unexpected GitHub API endpoint: {endpoint}")

        def command(*args, **kwargs):
            if args[:2] == ("gh", "api"):
                return json.dumps([])
            if args[2] == "create":
                raise create_error
            return ""

        with patch.object(publish, "gh_api", side_effect=api), \
             patch.object(publish, "run", side_effect=command) as gh, \
             patch.object(publish.time, "sleep") as sleep:
            with self.assertRaises(subprocess.CalledProcessError) as raised:
                publish.release(self.directory, metadata)

        self.assertIs(raised.exception, create_error)
        self.assertEqual(sum(call.args[2] == "create" for call in gh.call_args_list), 1)
        self.assertEqual(sleep.call_count, 3)

    def test_complete_published_release_is_verified_without_mutations(self):
        metadata = prepare.prepare(self.directory)
        ref = [{"ref": f"refs/tags/{metadata['tag']}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        names = self.required_release_assets(metadata)
        state = self.release_state(metadata, False, names)
        with patch.object(publish, "gh_api", side_effect=[state, ref, state, ref]) as api, \
             patch.object(publish, "run", side_effect=self.release_download) as command:
            publish.release(self.directory, metadata)
        self.assertEqual(api.call_count, 4)
        self.assertEqual(command.call_count, 4)
        self.assertTrue(all(call.args[2] == "download" for call in command.call_args_list))

    def test_draft_checks_all_existing_assets_before_adding_missing_ones(self):
        metadata = prepare.prepare(self.directory)
        ref = [{"ref": f"refs/tags/{metadata['tag']}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        state = {"tag_name": metadata["tag"], "draft": True,
                 "assets": [{"name": "release.json"}]}
        def corrupt_download(*args, **kwargs):
            if args[2] == "download":
                destination = Path(args[args.index("--dir") + 1])
                (destination / "release.json").write_bytes(b"different published metadata")
            return ""
        with patch.object(publish, "gh_api", side_effect=[state, ref]), \
             patch.object(publish, "run", side_effect=corrupt_download) as command:
            with self.assertRaisesRegex(ValueError, "differs"):
                publish.release(self.directory, metadata)
        self.assertEqual(command.call_count, 1)
        self.assertEqual(command.call_args.args[2], "download")

    def test_published_release_rejects_missing_asset_without_uploading(self):
        metadata = prepare.prepare(self.directory)
        ref = [{"ref": f"refs/tags/{metadata['tag']}",
                "object": {"type": "commit", "sha": metadata["commit"]}}]
        state = {"tag_name": metadata["tag"], "draft": False,
                 "assets": [{"name": metadata["archive"]}]}
        with patch.object(publish, "gh_api", side_effect=[state, ref]), \
             patch.object(publish, "run", side_effect=self.release_download) as command:
            with self.assertRaisesRegex(ValueError, "Published release lacks"):
                publish.release(self.directory, metadata)
        self.assertTrue(all(call.args[2] == "download" for call in command.call_args_list))


if __name__ == "__main__":
    unittest.main()
