"""A mail server, its webmail and this canister on a local network, with the mock
of AWS: README.md, "Smoke test".

  make smoke WASMS=<folder>        for a person, until Ctrl-C
  make smoke-check WASMS=<folder>  checks by itself, and ends
"""

# pylint: disable=missing-function-docstring

import argparse
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Callable, List, Optional

from mock_aws.access import KEY_ID, SECRET
from mock_aws.server import Mock

DOMAIN = "shop.example"
# The mail server's test build waits seconds where the real one waits minutes
TEST_SERVER, REAL_SERVER = "email-canister-test.wasm", "email-canister.wasm"
WASMS = ["mail-sender-test.wasm", "webmail.wasm"]
SENDER, BACKEND, WEBMAIL = "mail-sender", "mail-server", "webmail"
STATES = ["queued", "sending", "sent", "rejected", "unknown"]

PROJECT = """canisters:
  - name: mail-sender
    build:
      steps:
        - type: pre-built
          path: mail-sender-test.wasm
  - name: mail-server
    build:
      steps:
        - type: pre-built
          path: mail-server.wasm
  - name: webmail
    build:
      steps:
        - type: pre-built
          path: webmail.wasm
networks:
  - name: local
    mode: managed
    gateway:
      port: 0
    ii: true
environments:
  - name: local
    network: local
"""

LOOK = """record { name = "Smoke test"; label = "Mail"; tagline = ""; dark = true;
  roles = vec {}; families = vec {}; fonts = vec {}; logo = null;
  background = null; icons = vec {}; apple_touch = null; files = vec {} }"""


class Setup:
    """The local network and the three canisters on it"""

    def __init__(self, folder: Path, identity: str) -> None:
        self.folder = folder
        self.identity = identity
        self.quick = True

    def icp(self, *args: str, local: bool = True) -> str:
        where = ["--environment", "local", "--identity", self.identity]
        done = subprocess.run(
            ["icp", *args, *(where if local else [])],
            cwd=self.folder,
            capture_output=True,
            text=True,
            check=False,
        )
        if done.returncode != 0:
            raise RuntimeError(f"icp {args[0]}: {done.stdout}{done.stderr}")
        return done.stdout.strip()

    def call(self, canister: str, method: str, argument: str = "()") -> str:
        return self.icp("canister", "call", canister, method, argument)

    def id(self, canister: str) -> str:
        return self.icp("canister", "status", canister, "--id-only")

    def start(self, wasms: Path) -> None:
        project = self.folder / "icp.yaml"
        if project.is_file() and project.read_text(encoding="utf-8") == PROJECT:
            if self.runs():
                raise RuntimeError(
                    f"A smoke test still runs in {self.folder}. End it, or stop what "
                    f'is left of it with: cd "{self.folder}" && icp network stop'
                )
            shutil.rmtree(self.folder)
        elif self.folder.exists() and any(self.folder.iterdir()):
            raise RuntimeError(
                f"{self.folder} has other files. Name an empty folder, or delete it"
            )
        self.folder.mkdir(parents=True, exist_ok=True)
        project.write_text(PROJECT, encoding="utf-8")
        for name in WASMS:
            shutil.copyfile(wasms / name, self.folder / name)
        self.quick = (wasms / TEST_SERVER).is_file()
        server = TEST_SERVER if self.quick else REAL_SERVER
        shutil.copyfile(wasms / server, self.folder / "mail-server.wasm")
        print(f"The mail server is {server}")
        if self.identity not in self.icp("identity", "list", local=False).split():
            # A key for a local network only
            self.icp(
                *("identity", "new", self.identity, "--storage", "plaintext"),
                local=False,
            )
        print("Starting the local network and the canisters", flush=True)
        self.icp("network", "start", "-d", local=False)

    def runs(self) -> bool:
        try:
            self.icp("network", "status", local=False)
        except RuntimeError as problem:
            if "is not running" in str(problem):
                return False
            raise
        return True

    def stop(self) -> None:
        self.icp("network", "stop", local=False)

    def install(self) -> None:
        for name in (SENDER, BACKEND, WEBMAIL):
            self.icp("canister", "create", name)
        backend, webmail, sender = map(self.id, (BACKEND, WEBMAIL, SENDER))
        settings = {
            SENDER: "()",
            WEBMAIL: f'(record {{ backend = principal "{backend}"; network = "local"; '
            f"domains = vec {{}}; mail_domain = null; "
            f"shows = variant {{ webmail = {LOOK} }} }})",
            BACKEND: f'(record {{ domain = "{DOMAIN}"; claim_hash = blob "'
            + "\\00" * 32
            + f'"; managed = opt true; bridge = opt principal "{sender}"; '
            f'webmail = opt principal "{webmail}"; domain_canister = null }})',
        }
        for name, argument in settings.items():
            file = self.folder / f"{name}.did"
            file.write_text(argument, encoding="utf-8")
            self.icp(
                *("deploy", name, "--mode", "reinstall", "--yes"),
                *("--args-file", str(file)),
            )
        self.icp("canister", "top-up", "--amount", "20t", SENDER)

    def connect(self, mock: Mock) -> None:
        """What a controller of the sending canister does once"""
        backend = self.id(BACKEND)
        mock.change(sites={"*": backend})
        self.call(SENDER, "dev_server", f'("{mock.url}")')
        settings = self.call(SENDER, "get_settings")
        for name, value in [
            ("account", mock.account),
            ("configuration_set", mock.ses.configuration_set),
            ("queue", mock.queue.path.rpartition("/")[2]),
        ]:
            settings, found = re.subn(
                rf'\b{name} = ""', f'{name} = "{value}"', settings
            )
            assert found == 1, settings
        self.call(SENDER, "set_settings", settings)
        self.call(
            SENDER,
            "set_customer",
            f'(principal "{backend}", record {{ trusted = true; per_day = 0 }})',
        )
        said = self.call(
            SENDER,
            "set_key",
            f'(record {{ access_key_id = "{KEY_ID}"; secret_access_key = "{SECRET}" }})',
        )
        assert "is in use" in said, said
        if not self.quick:
            return
        # A mail that must wait is tried again after seconds, not minutes
        second = 1_000_000_000
        times = f"({5 * second}, {10 * second}, {3 * 86_400 * second})"
        self.call(BACKEND, "dev_outbox_later", times)

    def add_person(self, principal: str, local: str) -> None:
        self.call(
            BACKEND,
            "admin_create_mailbox",
            f'(record {{ local = "{local}"; quota_bytes = null; '
            f'first_member = opt principal "{principal}" }})',
        )

    def domain_ready(self) -> None:
        """The mail server asks for its records, as the Admin page does"""
        backend = f'(principal "{self.id(BACKEND)}")'
        wait(
            lambda: 'state = "ready"' in self.call(SENDER, "domains", backend)
            or not self.call(BACKEND, "admin_names_check"),
            f"{DOMAIN} is ready",
            pause=16,  # it looks once in 15 seconds at most
            seconds=300,
        )


def wait(
    done: Callable[[], bool], what: str, pause: float = 2, seconds: float = 120
) -> None:
    end = time.time() + seconds
    while not done():
        if time.time() > end:
            raise RuntimeError(f"Not after {seconds:.0f} seconds: {what}")
        time.sleep(pause)
    print(f"  ok: {what}", flush=True)


class Check:
    """What the person would do, by calls to the mail server"""

    def __init__(self, setup: Setup, mock: Mock) -> None:
        self.setup = setup
        self.mock = mock
        self.sent = 0
        # The real mail server tries again after 10 minutes, then after 20
        self.patience = 240 if setup.quick else 2400
        me = setup.icp(
            "identity", "principal", "--identity", setup.identity, local=False
        )
        setup.add_person(me, "check")

    def send(self, to: str, subject: str) -> str:
        self.sent += 1
        said = self.setup.call(
            BACKEND,
            "mail_send",
            f'("check", record {{ client_id = "smoke-{self.sent}"; to = vec {{ "{to}" '
            f'}}; cc = vec {{}}; bcc = vec {{}}; subject = "{subject}"; '
            'html_body = "<p>Hello</p>"; attachments = vec {} })',
        )
        found = re.search(r"\(([\d_]+)", said)
        assert found, said
        return found.group(1)

    def shown(self, number: str) -> str:
        return self.setup.call(BACKEND, "mail_outbox_get", f'("check", {number})')

    def state(self, number: str) -> str:
        found = re.search(r"\bstate = (\d)", self.shown(number))
        assert found
        return STATES[int(found.group(1))]

    def arrived(self, subject: str) -> int:
        return sum(1 for mail in self.mock.ses.mails if mail.subject == subject)

    def run(self) -> None:
        self.arrives()
        self.bounces()
        self.waits_and_goes_once()
        self.is_never_sent_again()
        assert not self.mock.problems, self.mock.problems

    def arrives(self) -> None:
        one = self.send("bob@there.example", "First")
        wait(lambda: self.state(one) == "sent", "a mail is sent")
        assert self.arrived("First") == 1
        assert self.mock.ses.mails[-1].sender == f"check@{DOMAIN}"

    def bounces(self) -> None:
        one = self.send("bounce@simulator.amazonses.com", "Bounce")
        wait(lambda: self.state(one) == "sent", "a mail to nobody is sent")
        wait(lambda: '"bounced"' in self.shown(one), "and the bounce is shown", 5, 240)

    def waits_and_goes_once(self) -> None:
        self.mock.change(fault="throttled")
        one = self.send("bob@there.example", "Waits")
        wait(lambda: "too busy" in self.shown(one), "a mail waits while Amazon is busy")
        assert self.arrived("Waits") == 0
        self.mock.change(fault="")
        wait(
            lambda: self.state(one) == "sent",
            "and is sent after that",
            5,
            self.patience,
        )
        assert self.arrived("Waits") == 1

    def is_never_sent_again(self) -> None:
        self.mock.change(fault="taken_lost")
        one = self.send("bob@there.example", "In doubt")
        wait(
            lambda: self.arrived("In doubt") > 0, "Amazon took a mail, and said nothing"
        )
        self.mock.change(down=["*"])
        two = self.send("bob@there.example", "While it is down")
        time.sleep(20)
        assert self.state(two) in ("queued", "sending"), self.shown(two)
        # Our code asks once. The network can repeat a request whose connection
        # broke, so this is no exact number.
        before = self.arrived("In doubt")
        self.mock.change(down=[], fault="")
        wait(lambda: self.state(one) == "sent", "its report says that it left", 5, 240)
        wait(
            lambda: self.state(two) == "sent",
            "the one behind it leaves too",
            5,
            self.patience,
        )
        assert self.arrived("In doubt") == before
        assert self.arrived("While it is down") == 1


def for_a_person(setup: Setup, mock: Mock) -> None:
    status = setup.icp("network", "status", "--json", local=False)
    port = re.search(r'"gateway_url":\s*"[^"]*:(\d+)', status)
    assert port, status
    print(
        f"\n1. Open http://{setup.id(WEBMAIL)}.localhost:{port.group(1)} and sign in."
    )
    print("   The local Internet Identity asks for a number: take any.")
    principal = input("2. Paste the id that the page shows: ").strip()
    setup.add_person(principal, "me")
    setup.call(BACKEND, "admin_add_admin", f'(principal "{principal}")')
    print(f"3. Reload the page. You write as me@{DOMAIN}.")
    print(f"4. What Amazon gets, and what goes wrong there: {mock.url}/")
    print("   bounce@simulator.amazonses.com bounces, complaint@... complains.")
    print("Ctrl-C ends all.", flush=True)
    while True:
        time.sleep(3600)


def main(arguments: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wasms", type=Path, required=True)
    parser.add_argument("--folder", type=Path, default=Path("build/smoke"))
    parser.add_argument("--identity", default="mail-sender-test")
    parser.add_argument("--check", action="store_true")
    options = parser.parse_args(arguments)
    missing = [name for name in WASMS if not (options.wasms / name).is_file()]
    if not any((options.wasms / name).is_file() for name in (TEST_SERVER, REAL_SERVER)):
        missing.append(f"{TEST_SERVER} or {REAL_SERVER}")
    if options.wasms.resolve().is_relative_to(options.folder.resolve()):
        print(f"The wasms can't be in {options.folder}: each run empties it")
        return 1
    if missing:
        print(f"Not in {options.wasms}: {', '.join(missing)}")
        return 1
    setup = Setup(options.folder.resolve(), options.identity)
    mock = Mock()
    mock.start()
    try:
        return run(setup, mock, options.wasms, options.check)
    finally:
        mock.close()


def run(setup: Setup, mock: Mock, wasms: Path, check: bool) -> int:
    try:
        setup.start(wasms)
    except RuntimeError as problem:
        print(problem)
        return 1
    try:
        setup.install()
        setup.connect(mock)
        setup.domain_ready()
        if check:
            Check(setup, mock).run()
            print("All fine")
        else:
            for_a_person(setup, mock)
    except KeyboardInterrupt:
        return 1 if check else 0  # a person ends it this way
    finally:
        setup.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
