"""The build files agree with each other"""

# pylint: disable=missing-function-docstring

import re
import tomllib
from pathlib import Path

ROOT = Path(__file__).parent.parent


def test__the_test_build_is_the_same_but_for_its_hooks() -> None:
    real = tomllib.loads((ROOT / "icpp.toml").read_text())
    test = tomllib.loads((ROOT / "icpp-test.toml").read_text())
    assert test["build-library"] == real["build-library"]
    changed = {"canister", "did_path", "cpp_compile_flags"}
    assert test["build-wasm"].keys() == real["build-wasm"].keys()
    for name in real["build-wasm"].keys() - changed:
        assert test["build-wasm"][name] == real["build-wasm"][name], name
    assert real["build-wasm"]["cpp_compile_flags"] == []
    assert test["build-wasm"]["cpp_compile_flags"] == ["-DMAIL_SENDER_TEST_HOOKS"]


def test__a_deploy_to_mainnet_has_no_test_build() -> None:
    environments = (ROOT / "icp.yaml").read_text().split("\nenvironments:\n")[1]
    mainnet = environments.split("  - name: ic\n")[1]
    assert mainnet == "    network: ic\n    canisters:\n      - mail-sender\n"


def test__the_test_did_only_adds_dev_methods() -> None:
    real = (ROOT / "src" / "mail-sender.did").read_text().rstrip()
    test = (ROOT / "test" / "mail-sender-test.did").read_text()
    assert real[:-1] in test
    added = test.split(real[:-1])[1]
    names = re.findall(r'"(\w+)" :', added)
    assert names and all(name.startswith("dev_") for name in names)
    assert "dev_" not in real


def test__the_reproducible_build_has_the_pinned_toolchain() -> None:
    pinned = re.search(r"icpp-pro==\S+", (ROOT / "requirements.txt").read_text())
    assert pinned
    assert pinned.group(0) + " " in (ROOT / "docker" / "Dockerfile").read_text()
