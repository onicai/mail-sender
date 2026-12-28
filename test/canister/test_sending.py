"""Mail through the mock of AWS, with real HTTPS outcalls of a local replica.

$ make build-test
$ icp network start -d
$ make test-canister TEST_IDENTITY=<a test identity>

Reinstalls the mail-sender-test canister.
"""

# pylint: disable=missing-function-docstring, redefined-outer-name, unused-argument

import threading
import time
from typing import Iterator, List

import pytest

from mock_aws.access import KEY_ID, SECRET
from mock_aws.server import Mock

from .support import CANISTER, DOMAIN, call, icp, mail, number, summary


@pytest.fixture(scope="module")
def server() -> Iterator[Mock]:
    mock = Mock()
    mock.start()
    yield mock
    mock.close()


@pytest.fixture(scope="module", autouse=True)
def canister(server: Mock, network: str, identity: str, principal: str) -> None:
    icp("deploy", CANISTER, "--mode", "reinstall", "--yes", identity=identity)
    icp("canister", "top-up", "--amount", "20t", CANISTER, identity=identity)
    # A mail server is a canister; here the test's own identity stands in
    me = principal.strip()
    call("dev_server", f'("{server.url}")')
    call(
        "set_customer", f'(principal "{me}", record {{ trusted = true; per_day = 0 }})'
    )
    settings = call("get_settings")
    for name, value in [
        ("account", server.account),
        ("configuration_set", server.ses.configuration_set),
        ("queue", "mail-sender-reports"),
    ]:
        assert f'{name} = ""' in settings
        settings = settings.replace(f'{name} = ""', f'{name} = "{value}"')
    call("set_settings", settings)
    call("dev_domain", f'(principal "{me}", "{DOMAIN}", "ready")')
    server.add_customer(me, DOMAIN)
    hand_in = (
        f'(record {{ access_key_id = "{KEY_ID}"; secret_access_key = "{SECRET}" }})'
    )
    assert "works and is in use" in call("set_key", hand_in), server.problems


@pytest.fixture(autouse=True)
def fresh(server: Mock, canister: None) -> None:
    server.change(fault="", reports="normal")
    server.ses.mails.clear()
    assert "in use" in call("test_key", f'("{KEY_ID}")')


def test__a_mail_goes_out_once(server: Mock) -> None:
    assert "sent" in call("relaySend", mail("once"))
    assert "sent" in call("relaySend", mail("once"))
    assert len(server.ses.mails) == 1, server.requests
    sent = server.ses.mails[0]
    assert sent.sender == f"alice@{DOMAIN}"
    assert sent.to == ["bob@there.example"]
    assert sent.subject == "Grüße"
    assert not server.problems


def test__a_refused_mail_is_rejected(server: Mock) -> None:
    server.change(fault="refused")
    reply = call("relaySend", mail("refused"))
    assert "rejected" in reply and "Bad file for (address)" in reply


def test__a_busy_amazon_is_later(server: Mock) -> None:
    server.change(fault="throttled")
    assert "later" in call("relaySend", mail("busy"))
    server.change(fault="")
    assert "sent" in call("relaySend", mail("busy"))


@pytest.mark.parametrize("mode", ["taken_broken", "taken_lost", "lost"])
def test__without_a_clear_answer_it_is_never_sent_again(
    server: Mock, mode: str
) -> None:
    number = mode.replace("_", "-")
    # A report would say that it left
    server.change(fault=mode, reports="never")
    assert "sending" in call("relaySend", mail(number))
    reached = len(server.ses.mails)
    # The network's own code can repeat a request whose connection broke
    assert reached >= (0 if mode == "lost" else 1)
    summary(f"A mail to an Amazon that is {mode} reached it {reached} time(s)")
    assert "later" in call("relaySend", mail())
    server.change(fault="")
    assert "in use" in call("test_key", f'("{KEY_ID}")')
    assert "sending" in call("relaySend", mail(number))
    assert len(server.ses.mails) == reached


def test__two_calls_at_once_send_one_mail(server: Mock) -> None:
    server.change(fault="slow")
    replies: List[str] = []
    calls = [
        threading.Thread(target=lambda: replies.append(call("relaySend", mail("two"))))
        for _ in range(2)
    ]
    for one in calls:
        one.start()
        time.sleep(1)
    for one in calls:
        one.join()
    assert len(server.ses.mails) == 1
    assert len(replies) == 2
    assert any("sending" in reply for reply in replies), replies
    assert any("sent" in reply for reply in replies), replies


def test__a_domain_becomes_ready(server: Mock, principal: str) -> None:
    domain = "shop.example"
    me = principal.strip()
    server.change(sites={"*": me})
    assert "later" in call("relaySend", mail(domain=domain))
    argument = f'(record {{ domain = "{domain}" }})'
    before = number(call("status"), "cycles")
    assert "preparing" in call("relayDomain", argument)
    began = time.time()
    while "ready = true" not in (now := call("relayDomain", argument)):
        assert time.time() - began < 180, now + str(server.requests)
        time.sleep(3)
    cost = before - number(call("status"), "cycles")
    summary(f"A new domain costs {cost / 1e6:.0f} million cycles")
    token = server.ses.identities[domain]["tokens"][0]
    assert f"{token}._domainkey.{domain}" in now
    assert "sent" in call("relaySend", mail(domain=domain))
    assert server.ses.mails[-1].tenant == me
    assert not server.problems


def test__a_bounce_is_read_from_the_queue(server: Mock) -> None:
    server.queue.messages.clear()
    waiting = number(call("status"), "reports_waiting")
    assert "sent" in call("relaySend", mail(to=["bounce@simulator.amazonses.com"]))
    # Not the queue's length: the canister also empties it by itself, each minute
    assert server.outcomes[server.ses.mails[-1].id] == ["Send", "Bounce"]
    began = time.time()
    while server.queue.messages:
        assert time.time() - began < 60, call(
            "log", "(record { before = null; limit = 20 })"
        )
        call("dev_work")
        time.sleep(3)
    # It waits there, as this customer is no canister that could take it
    assert number(call("status"), "reports_waiting") == waiting + 1
    assert not server.problems


def test__what_a_mail_costs(server: Mock) -> None:
    def cycles() -> int:
        return number(call("status"), "cycles")

    sizes = [("1 KB", "x" * 1_000, ""), ("75 KB", "", "YWJj" * 18_750)]
    for name, html, attachment in sizes:
        before = cycles()
        for _ in range(5):
            assert "sent" in call("relaySend", mail(html=html, attachment=attachment))
        cost = (before - cycles()) / 5
        summary(f"A mail of {name} costs {cost / 1e6:.0f} million cycles")
        assert cost < 1_000_000_000


def test__an_upgrade_keeps_the_key_and_the_results(server: Mock, identity: str) -> None:
    assert "sent" in call("relaySend", mail("kept"))
    icp("canister", "stop", CANISTER, identity=identity)
    icp("deploy", CANISTER, "--mode", "upgrade", "--yes", identity=identity)
    icp("canister", "start", CANISTER, identity=identity)
    call("dev_server", f'("{server.url}")')
    assert "sent" in call("relaySend", mail("kept"))
    assert len(server.ses.mails) == 1
    assert "sent" in call("relaySend", mail())
