"""The mock of AWS, asked by botocore, which is Amazon's own client"""

# pylint: disable=missing-function-docstring, redefined-outer-name

import base64
import http.client
import json
from typing import Any, Dict, Iterator, List

import botocore.session
import pytest
from botocore.auth import SigV4Auth
from botocore.awsrequest import AWSRequest
from botocore.config import Config
from botocore.exceptions import ClientError, ConnectionClosedError

from mock_aws import access
from mock_aws.model import Refusal, problems
from mock_aws.server import Mock

CUSTOMER = "aaaaa-aaaaa-aaaaa-aaaaa-cai"
DOMAIN = "shop.example"
ARN = "arn:aws:ses:us-east-2:123456789012:"


@pytest.fixture
def mock() -> Iterator[Mock]:
    one = Mock()
    one.start()
    yield one
    one.close()


def client(mock: Mock, service: str, secret: str = access.SECRET) -> Any:
    """botocore signs for Amazon's own host. The request then goes to the mock,
    as the canister's test build does it."""
    host = {"sesv2": "email", "sqs": "sqs"}[service] + ".us-east-2.api.aws"
    out = botocore.session.get_session().create_client(
        service,
        region_name="us-east-2",
        endpoint_url=f"https://{host}",
        aws_access_key_id=access.KEY_ID,
        aws_secret_access_key=secret,
        config=Config(retries={"total_max_attempts": 1}),
    )

    def to_mock(request: AWSRequest, **_: Any) -> None:
        request.url = request.url.replace("https://", mock.url + "/", 1)

    out.meta.events.register("before-send", to_mock)
    return out


def ready(mock: Mock) -> Any:
    ses = client(mock, "sesv2")
    ses.create_email_identity(EmailIdentity=DOMAIN)
    ses.create_tenant(TenantName=CUSTOMER)
    for resource in (f"identity/{DOMAIN}", "configuration-set/mail-sender"):
        ses.create_tenant_resource_association(
            TenantName=CUSTOMER, ResourceArn=ARN + resource
        )
    return ses


def mail(to: str = "bob@there.example", **more: Any) -> Dict[str, Any]:
    simple = {
        "Subject": {"Data": "Grüße", "Charset": "UTF-8"},
        "Body": {"Html": {"Data": "<p>Hello</p>", "Charset": "UTF-8"}},
        **more.pop("simple", {}),
    }
    return {
        "FromEmailAddress": f"alice@{DOMAIN}",
        "Destination": {"ToAddresses": [to]},
        "Content": {"Simple": simple},
        "ConfigurationSetName": "mail-sender",
        "TenantName": CUSTOMER,
        "EmailTags": [{"Name": "mail", "Value": "7"}],
        **more,
    }


def error(call: Any, **params: Any) -> str:
    with pytest.raises(ClientError) as caught:
        call(**params)
    return str(caught.value.response["Error"]["Code"])


def reports(mock: Mock) -> List[Dict[str, Any]]:
    sqs = client(mock, "sqs")
    url = "https://sqs.us-east-2.amazonaws.com/123456789012/mail-sender-reports"
    got = sqs.receive_message(QueueUrl=url, MaxNumberOfMessages=10).get("Messages", [])
    if got:
        sqs.delete_message_batch(
            QueueUrl=url,
            Entries=[
                {"Id": str(n), "ReceiptHandle": one["ReceiptHandle"]}
                for n, one in enumerate(got)
            ],
        )
    return [json.loads(json.loads(one["Body"])["Message"]) for one in got]


def test__a_mail_arrives_and_is_reported(mock: Mock) -> None:
    sent = ready(mock).send_email(**mail())
    assert [one.subject for one in mock.ses.mails] == ["Grüße"]
    found = reports(mock)
    assert [one["eventType"] for one in found] == ["Send", "Delivery"]
    assert {one["mail"]["messageId"] for one in found} == {sent["MessageId"]}
    assert found[0]["mail"]["tags"]["mail"] == ["7"]
    assert not reports(mock)
    assert not mock.problems


@pytest.mark.parametrize(
    "to, kinds, detail",
    [
        ("bounce+a@simulator.amazonses.com", ["Send", "Bounce"], "Permanent"),
        ("complaint@simulator.amazonses.com", ["Send", "Delivery", "Complaint"], ""),
        ("ooto@simulator.amazonses.com", ["Send", "Delivery", "Bounce"], "Transient"),
        ("suppressionlist@simulator.amazonses.com", ["Send", "Bounce"], "Permanent"),
        ("success@simulator.amazonses.com", ["Send", "Delivery"], ""),
    ],
)
def test__the_simulators_addresses(
    mock: Mock, to: str, kinds: List[str], detail: str
) -> None:
    ready(mock).send_email(**mail(to))
    found = reports(mock)
    assert [one["eventType"] for one in found] == kinds
    assert found[-1].get("bounce", {}).get("bounceType", "") == detail


def test__a_wrong_secret_is_refused(mock: Mock) -> None:
    ses = client(mock, "sesv2", "another")
    assert error(ses.get_account) == "InvalidSignatureException"
    mock.keys = {}
    assert error(ses.get_account) == "UnrecognizedClientException"


def test__only_the_rights_of_the_policy(mock: Mock) -> None:
    ses = client(mock, "sesv2")
    assert error(ses.list_tenants) == "AccessDeniedException"
    mock.rights["Statement"] = []
    assert error(ses.get_account) == "AccessDeniedException"


def test__a_field_that_amazon_does_not_know(mock: Mock) -> None:
    signed = AWSRequest(
        "POST",
        "https://email.us-east-2.api.aws/v2/email/tenants",
        data=b'{"TenantNam":"x"}',
        headers={"content-type": "application/json"},
    )
    session = botocore.session.get_session()
    session.set_credentials(access.KEY_ID, access.SECRET)
    SigV4Auth(session.get_credentials(), "ses", "us-east-2").add_auth(signed)
    link = http.client.HTTPConnection(mock.url.rpartition("/")[2])
    headers = dict(signed.headers.items())
    link.request(
        "POST", "/email.us-east-2.api.aws/v2/email/tenants", signed.data, headers
    )
    reply = link.getresponse()
    assert reply.status == 400
    assert b".TenantNam: unknown" in reply.read()
    assert mock.problems


def test__what_amazon_refuses(mock: Mock) -> None:
    ses = ready(mock)

    def with_file(name: str, data: bytes) -> Dict[str, Any]:
        return mail(
            simple={"Attachments": [{"FileName": name, "RawContent": data}]},
        )

    refused = [
        mail(FromEmailAddress="alice@other.example"),
        with_file("run.exe", b"x"),
        mail("no address"),
        mail(ConfigurationSetName="other"),
        mail(TenantName="other"),
    ]
    codes = [error(ses.send_email, **one) for one in refused]
    assert codes == [
        "MessageRejected",
        "BadRequestException",
        "BadRequestException",
        "AccessDeniedException",
        "NotFoundException",
    ]
    mock.change(sandbox=True)
    assert error(ses.send_email, **mail()) == "MessageRejected"
    ses.send_email(**mail("success@simulator.amazonses.com"))
    mock.change(sandbox=False, quota=0)
    assert error(ses.send_email, **mail()) == "TooManyRequestsException"
    mock.change(quota=100, account="paused")
    assert error(ses.send_email, **mail()) == "SendingPausedException"
    assert ses.get_account()["SendingEnabled"] is False
    mock.change(account="ok", paused_tenants=[CUSTOMER])
    assert error(ses.send_email, **mail()) == "SendingPausedException"
    assert ses.get_tenant(TenantName=CUSTOMER)["Tenant"]["SendingStatus"] == "DISABLED"
    mock.change(paused_tenants=[], no_records=[DOMAIN])
    assert error(ses.send_email, **mail()) == "MessageRejected"
    shown = ses.get_email_identity(EmailIdentity=DOMAIN)
    assert shown["DkimAttributes"]["Status"] == "PENDING"
    assert len(shown["DkimAttributes"]["Tokens"]) == 3
    assert len(mock.ses.mails) == 1


def test__a_domain_in_use_is_not_deleted(mock: Mock) -> None:
    ses = ready(mock)
    use = {"TenantName": CUSTOMER, "ResourceArn": ARN + f"identity/{DOMAIN}"}
    one = {"EmailIdentity": DOMAIN}
    assert error(ses.delete_email_identity, **one) == "BadRequestException"
    ses.delete_tenant_resource_association(**use)
    assert error(ses.delete_tenant_resource_association, **use) == "NotFoundException"
    ses.delete_email_identity(**one)
    assert error(ses.get_email_identity, **one) == "NotFoundException"


def test__requests_that_make_no_sense(mock: Mock) -> None:
    sqs = client(mock, "sqs")
    url = "https://sqs.us-east-2.amazonaws.com/123456789012/mail-sender-reports"
    mock.queue.put("one")
    for receipt in ("", "receipt-invented"):
        entry = {"Id": "0", "ReceiptHandle": receipt}
        got = sqs.delete_message_batch(QueueUrl=url, Entries=[entry])
        assert [one["Id"] for one in got["Failed"]] == ["0"]
    assert len(mock.queue.messages) == 1
    shape = sqs.meta.service_model.operation_model("ReceiveMessage").input_shape
    asked = {"QueueUrl": url, "MaxNumberOfMessages": 1.5}
    assert "no number" in str(problems(shape, asked, ""))
    with pytest.raises(Refusal):
        access.check_date("20261301T000000Z", "20261301")
    before = mock.settings.down
    for wrong in ({"down": [123]}, {"sites": {"a.example": None}}):
        with pytest.raises(ValueError):
            mock.settings.change(wrong)
    assert mock.settings.down == before


def test__a_virus_is_rejected_later(mock: Mock) -> None:
    data = b"X5O!P%@AP[4\\PZX54(P^)7CC)7}$EICAR-STANDARD-ANTIVIRUS-TEST-FILE!$H+H*"
    files = [{"FileName": "a.txt", "RawContent": data}]
    ready(mock).send_email(**mail(simple={"Attachments": files}))
    assert reports(mock)[0]["reject"]["reason"] == "Bad content"


@pytest.mark.parametrize(
    "fault, taken, code",
    [
        ("refused", 0, "MessageRejected"),
        ("throttled", 0, "TooManyRequestsException"),
        ("no_right", 0, "AccessDeniedException"),
        ("broken", 0, "InternalFailure"),
        ("taken_broken", 1, "InternalFailure"),
        ("lost", 0, ""),
        ("taken_lost", 1, ""),
    ],
)
def test__faults(mock: Mock, fault: str, taken: int, code: str) -> None:
    ses = ready(mock)
    mock.change(fault=fault, times=1)
    if code:
        assert error(ses.send_email, **mail()) == code
    else:
        with pytest.raises(ConnectionClosedError):
            ses.send_email(**mail())
    assert len(mock.ses.mails) == taken
    ses.send_email(**mail())
    assert len(mock.ses.mails) == taken + 1


def test__a_repeated_request_goes_twice(mock: Mock) -> None:
    ses = ready(mock)
    mock.change(fault="repeated", times=1)
    ses.send_email(**mail())
    assert len({one["mail"]["messageId"] for one in reports(mock)}) == 2


@pytest.mark.parametrize("when, many", [("twice", 4), ("late", 0), ("never", 0)])
def test__reports_twice_late_or_never(mock: Mock, when: str, many: int) -> None:
    ses = ready(mock)
    mock.change(reports=when)
    ses.send_email(**mail())
    assert len(reports(mock)) == many


def get(mock: Mock, path: str) -> bytes:
    link = http.client.HTTPConnection(mock.url.rpartition("/")[2])
    link.request("GET", path)
    return link.getresponse().read()


def test__dns_and_websites(mock: Mock) -> None:
    ready(mock)
    token = mock.ses.identities[DOMAIN]["tokens"][0]

    def asked(name: str, kind: int) -> bytes:
        labels = b"".join(bytes([len(x)]) + x.encode() for x in name.split("."))
        query = b"\x12\x34\1\0\0\1\0\0\0\0\0\0" + labels + bytes([0, 0, kind, 0, 1])
        text = base64.urlsafe_b64encode(query).decode().rstrip("=")
        return get(mock, f"/dns.quad9.net/dns-query?dns={text}")

    assert b"\4dkim\x09amazonses\3com\0" in asked(f"{token}._domainkey.{DOMAIN}", 5)
    assert b"v=spf1 " in asked(f"bounces.{DOMAIN}", 16)
    assert asked("no.example", 5)[3] == 0x83  # no such name
    assert asked("no.example", 5)[:2] == b"\x12\x34"
    mock.change(sites={"*": CUSTOMER, "gone.example": 404})
    path = "/.well-known/ic-smtp-canister-id"
    assert get(mock, f"/{DOMAIN}{path}").decode() == CUSTOMER + "\n"
    assert get(mock, f"/gone.example{path}") == b""


def test__the_page_and_its_settings(mock: Mock) -> None:
    assert b"<h1>Mock of AWS</h1>" in get(mock, "/")
    ready(mock).send_email(**mail())
    assert json.loads(get(mock, "/mock/state"))["mails"][0]["subject"] == "Grüße"
    with pytest.raises(ValueError):
        mock.change(fault="other")
    with pytest.raises(ValueError):
        mock.change(nothing=1)
