"""What the replica tests share"""

# pylint: disable=missing-function-docstring

import itertools
import os
import re
import subprocess
from pathlib import Path
from typing import List, Optional

from icpp.smoketest import call_canister_api

ROOT = Path(__file__).parent.parent.parent
CANISTER = "mail-sender-test"
DOMAIN = "mail.example"
NUMBERS = itertools.count(1)


def icp(*args: str, identity: str) -> str:
    done = subprocess.run(
        ["icp", *args, "--environment", "local", "--identity", identity],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    assert done.returncode == 0, done.stdout + done.stderr
    return done.stdout


def call(method: str, argument: str = "()", identity: Optional[str] = None) -> str:
    return str(
        call_canister_api(
            icp_yaml_path=ROOT / "icp.yaml",
            canister_name=CANISTER,
            canister_method=method,
            canister_argument=argument,
            network="local",
            identity=identity,
        )
    )


def number(output: str, field: str) -> int:
    found = re.search(rf"\b{field} = ([\d_]+)", output)
    assert found, f"no {field} in {output}"
    return int(found.group(1).replace("_", ""))


def mail(
    outbox_id: Optional[str] = None,
    to: Optional[List[str]] = None,
    html: str = "<p>Hello</p>",
    attachment: str = "",
    domain: str = DOMAIN,
) -> str:
    recipients = "; ".join(f'"{address}"' for address in to or ["bob@there.example"])
    file = (
        f'record {{ filename = "a.pdf"; base64 = "{attachment}" }}'
        if attachment
        else ""
    )
    return (
        f'(record {{ outboxId = "{outbox_id or next(NUMBERS)}"; '
        f'fromUsername = "alice"; to = vec {{ {recipients} }}; cc = vec {{}}; '
        f'bcc = vec {{}}; subject = "Grüße"; htmlBody = "{html}"; '
        f"attachments = vec {{ {file} }}; "
        f'domain = opt "{domain}"; people = opt 3 }})'
    )


def summary(line: str) -> None:
    """Prints it, also into the run summary on CI"""
    print(line)
    if path := os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(path, "a", encoding="utf-8") as file:
            file.write(line + "\n\n")
