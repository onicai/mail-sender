"""What Amazon reports about a mail, in the forms of its documentation:
https://docs.aws.amazon.com/ses/latest/dg/event-publishing-retrieving-sns-contents.html
"""

# pylint: disable=missing-function-docstring

import itertools
import json
import time
from typing import Any, Dict, List, Tuple

from .ses import Mail, simulated

NUMBERS = itertools.count(1)
DETAIL_TYPES = {
    "Send": "Email Sent",
    "Delivery": "Email Delivered",
    "Bounce": "Email Bounced",
    "Complaint": "Email Complaint Received",
    "Reject": "Email Rejected",
}


def _time(at: float) -> str:
    return time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime(at))


def _bounce(kind: str, sub_type: str, addresses: List[str]) -> Dict[str, Any]:
    recipients: List[Dict[str, str]] = [{"emailAddress": one} for one in addresses]
    if sub_type == "MailboxFull":
        said = {"status": "4.2.2", "diagnosticCode": "smtp; 452 4.2.2 mailbox full"}
    else:
        said = {"status": "5.1.1", "diagnosticCode": "smtp; 550 5.1.1 user unknown"}
    if sub_type != "AutoReply":
        for one in recipients:
            one.update(action="failed", **said)
    return {
        "bounceType": kind,
        "bounceSubType": sub_type,
        "bouncedRecipients": recipients,
        "timestamp": _time(time.time()),
        "feedbackId": f"bounce-{next(NUMBERS)}",
        "reportingMTA": "dsn; a8-55.smtp-out.amazonses.com",
    }


def outcomes(mail: Mail, all_mail: str) -> List[Tuple[str, Dict[str, Any]]]:
    """The reports on a mail. all_mail: delivered, or what happens to every mail
    besides those to the simulator: bounced, full, complained or silence"""
    if mail.infected:
        return [("Reject", {"reject": {"reason": "Bad content"}})]
    groups: Dict[str, List[str]] = {}
    for address in mail.recipients:
        fate = {
            "bounce": "bounced",
            "complaint": "complained",
            "ooto": "auto",
            "suppressionlist": "suppressed",
            "": all_mail,
        }.get(simulated(address), "delivered")
        groups.setdefault(fate, []).append(address)
    out: List[Tuple[str, Dict[str, Any]]] = [("Send", {"send": {}})]
    arrived = [
        address
        for fate in ("delivered", "complained", "auto")
        for address in groups.get(fate, [])
    ]
    if arrived:
        delivery = {
            "timestamp": _time(time.time()),
            "processingTimeMillis": 500,
            "recipients": arrived,
            "smtpResponse": "250 2.6.0 Message received",
            "reportingMTA": "a8-55.smtp-out.amazonses.com",
        }
        out.append(("Delivery", {"delivery": delivery}))
    for fate, kind, sub_type in [
        ("bounced", "Permanent", "General"),
        ("full", "Transient", "MailboxFull"),
        ("suppressed", "Permanent", "Suppressed"),
        ("auto", "Transient", "AutoReply"),
    ]:
        if fate in groups:
            out.append(("Bounce", {"bounce": _bounce(kind, sub_type, groups[fate])}))
    if "complained" in groups:
        complaint = {
            "complainedRecipients": [
                {"emailAddress": one} for one in groups["complained"]
            ],
            "timestamp": _time(time.time()),
            "feedbackId": f"complaint-{next(NUMBERS)}",
            "complaintFeedbackType": "abuse",
        }
        out.append(("Complaint", {"complaint": complaint}))
    return out


def event(mail: Mail, kind: str, rest: Dict[str, Any], account: str) -> Dict[str, Any]:
    tags = {name: [value] for name, value in mail.tags.items()}
    tags["ses:configuration-set"] = [mail.configuration_set]
    tags["ses:from-domain"] = [mail.sender.rpartition("@")[2].rstrip("> ")]
    tags["ses:source-ip"] = ["192.0.2.0"]
    tags["ses:caller-identity"] = ["mail-sender"]
    headers = {"From": mail.sender, "Subject": mail.subject}
    return {
        "eventType": kind,
        "mail": {
            "timestamp": _time(mail.at),
            "source": mail.sender,
            "sendingAccountId": account,
            "messageId": mail.id,
            "destination": mail.recipients,
            "headersTruncated": False,
            "headers": [{"name": n, "value": v} for n, v in headers.items()],
            "commonHeaders": {
                "from": [mail.sender],
                "to": mail.to,
                "messageId": mail.id,
                "subject": mail.subject,
            },
            "tags": tags,
        },
        **rest,
    }


def wrapped(content: Dict[str, Any], envelope: str, region: str, account: str) -> str:
    """As the message in the queue: raw, sns or eventbridge"""
    if envelope == "sns":
        content = {
            "Type": "Notification",
            "MessageId": f"notification-{next(NUMBERS)}",
            "TopicArn": f"arn:aws:sns:{region}:{account}:mail-sender-reports",
            "Subject": "Amazon SES Email Event Notification",
            "Message": json.dumps(content),
            "Timestamp": _time(time.time()),
        }
    elif envelope == "eventbridge":
        content = {
            "version": "0",
            "id": f"event-{next(NUMBERS)}",
            "detail-type": DETAIL_TYPES[content["eventType"]],
            "source": "aws.ses",
            "account": account,
            "time": _time(time.time()),
            "region": region,
            "resources": [],
            "detail": content,
        }
    return json.dumps(content)
