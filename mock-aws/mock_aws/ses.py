"""Amazon SES: the account, the domains, the tenants, and the mails"""

# pylint: disable=missing-function-docstring

import base64
import hashlib
import itertools
import re
import time
from dataclasses import asdict, dataclass, field
from typing import Any, Callable, Dict, List, Optional, Set

from .model import Call, Refusal

SIMULATOR = "simulator.amazonses.com"
MOST_BYTES = 40 * 1024 * 1024
KEPT_MAILS = 1000
EICAR = b"EICAR-STANDARD-ANTIVIRUS-TEST-FILE"
# https://docs.aws.amazon.com/ses/latest/dg/attachments.html
REFUSED_FILES = set(
    "ade adp app asp bas bat cer chm cmd com cpl crt csh der exe fxp gadget hlp hta "
    "inf ins isp its js jse ksh lib lnk mad maf mag mam maq mar mas mat mau mav maw "
    "mda mdb mde mdt mdw mdz msc msh msh1 msh2 mshxml msh1xml msh2xml msi msp mst "
    "ops pcd pif plg prf prg reg scf scr sct shb shs sys ps1 ps1xml ps2 ps2xml psc1 "
    "psc2 tmp url vb vbe vbs vps vsmacros vss vst vsw vxd ws wsc wsf wsh xnk".split()
)


@dataclass
class Tenant:
    """A customer's own place in our account"""

    name: str
    id: str
    arn: str
    status: str = "ENABLED"
    resources: Set[str] = field(default_factory=set)


@dataclass
class Mail:  # pylint: disable=too-many-instance-attributes
    """One that Amazon took"""

    id: str
    at: float
    sender: str
    to: List[str]
    cc: List[str]
    bcc: List[str]
    subject: str
    html: str
    text: str
    attachments: List[Dict[str, Any]]
    tags: Dict[str, str]
    tenant: str
    configuration_set: str
    infected: bool = False

    @property
    def recipients(self) -> List[str]:
        return self.to + self.cc + self.bcc

    def shown(self) -> Dict[str, Any]:
        return asdict(self)


def _bare(address: str) -> str:
    found = re.search(r"<([^<>]+)>\s*$", address)
    return (found.group(1) if found else address).strip()


def _domain(address: str) -> str:
    return _bare(address).rpartition("@")[2].lower()


def simulated(address: str) -> str:
    """bounce for bounce+x@simulator.amazonses.com; empty for another address"""
    name, _, domain = _bare(address).lower().rpartition("@")
    return name.partition("+")[0] if domain == SIMULATOR else ""


class Ses:  # pylint: disable=too-many-instance-attributes
    """The state of one region of one account"""

    def __init__(self, account: str, region: str, configuration_set: str) -> None:
        self.arn = f"arn:aws:ses:{region}:{account}:"
        self.region = region
        self.configuration_set = configuration_set
        self.identities: Dict[str, Dict[str, Any]] = {}
        self.tenants: Dict[str, Tenant] = {}
        self.mails: List[Mail] = []
        self.sandbox = False
        self.quota = 50_000
        self.account = "ok"  # or paused, or suspended
        self.sent: List[float] = []  # when, one for each recipient
        self.numbers = itertools.count(1)
        self.found_records: Callable[[str], bool] = lambda domain: True

    # What a call needs a right for
    def resources(self, call: Call) -> List[str]:
        params = call.params
        if call.operation == "SendEmail":
            out = [self._identity_arn(_domain(params.get("FromEmailAddress", "")))]
            if name := params.get("ConfigurationSetName"):
                out.append(self.arn + "configuration-set/" + name)
            return out
        if "EmailIdentity" in params:
            return [self._identity_arn(params["EmailIdentity"])]
        if "TenantName" in params:
            tenant = self.tenants.get(params["TenantName"])
            out = [tenant.arn if tenant else self.arn + "tenant/new"]
            return out + ([params["ResourceArn"]] if "ResourceArn" in params else [])
        return ["*"]

    def answer(self, call: Call) -> Dict[str, Any]:
        name = re.sub(r"(?<!^)(?=[A-Z])", "_", call.operation).lower()
        handler = getattr(self, "_" + name, None)
        if handler is None:
            raise Refusal(501, "NotInTheMock", call.operation)
        return dict(handler(call.params))

    def _identity_arn(self, name: str) -> str:
        return self.arn + "identity/" + name

    def _get_account(self, _: Dict[str, Any]) -> Dict[str, Any]:
        return {
            "SendingEnabled": self.account == "ok",
            "ProductionAccessEnabled": not self.sandbox,
            "EnforcementStatus": (
                "SHUTDOWN" if self.account == "suspended" else "HEALTHY"
            ),
            "SendQuota": {
                "Max24HourSend": float(200 if self.sandbox else self.quota),
                "MaxSendRate": 1.0 if self.sandbox else 14.0,
                "SentLast24Hours": float(self._sent_today()),
            },
        }

    # Identities

    def _create_email_identity(self, params: Dict[str, Any]) -> Dict[str, Any]:
        name = params["EmailIdentity"].lower()
        if name in self.identities:
            raise Refusal(
                400, "AlreadyExistsException", f"Email identity {name} already exist."
            )
        if not re.fullmatch(r"([a-z0-9]([a-z0-9-]*[a-z0-9])?\.)+[a-z]{2,}", name):
            raise Refusal(400, "BadRequestException", "Invalid domain name")
        tokens = [
            base64.b32encode(hashlib.sha256(f"{name} {n}".encode()).digest())
            .decode()[:32]
            .lower()
            for n in range(3)
        ]
        self.identities[name] = {"tokens": tokens, "mail_from": ""}
        shown = self._shown(name)
        return {
            "IdentityType": shown["IdentityType"],
            "VerifiedForSendingStatus": shown["VerifiedForSendingStatus"],
            "DkimAttributes": shown["DkimAttributes"],
        }

    def _identity(self, params: Dict[str, Any]) -> str:
        name = str(params["EmailIdentity"]).lower()
        if name not in self.identities:
            raise Refusal(
                404, "NotFoundException", f"Email identity {name} does not exist."
            )
        return name

    def verified(self, name: str) -> bool:
        return name in self.identities and self.found_records(name)

    def _shown(self, name: str) -> Dict[str, Any]:
        verified = self.verified(name)
        out: Dict[str, Any] = {
            "IdentityType": "DOMAIN",
            "FeedbackForwardingStatus": True,
            "VerifiedForSendingStatus": verified,
            "VerificationStatus": "SUCCESS" if verified else "PENDING",
            "DkimAttributes": {
                "SigningEnabled": True,
                "Status": "SUCCESS" if verified else "PENDING",
                "Tokens": self.identities[name]["tokens"],
                "SigningHostedZone": "dkim.amazonses.com",
                "SigningAttributesOrigin": "AWS_SES",
                # Another moment for each node that asks
                "LastKeyGenerationTimestamp": time.time(),
            },
            "Policies": {},
            "Tags": [],
        }
        if mail_from := self.identities[name]["mail_from"]:
            out["MailFromAttributes"] = {
                "MailFromDomain": mail_from,
                "MailFromDomainStatus": "PENDING",
                "BehaviorOnMxFailure": "USE_DEFAULT_VALUE",
            }
        return out

    def _get_email_identity(self, params: Dict[str, Any]) -> Dict[str, Any]:
        return self._shown(self._identity(params))

    def _put_email_identity_mail_from_attributes(
        self, params: Dict[str, Any]
    ) -> Dict[str, Any]:
        name = self._identity(params)
        mail_from = params.get("MailFromDomain", "")
        if mail_from and not mail_from.endswith("." + name):
            raise Refusal(400, "BadRequestException", "Not a subdomain of the identity")
        self.identities[name]["mail_from"] = mail_from
        return {}

    def _delete_email_identity(self, params: Dict[str, Any]) -> Dict[str, Any]:
        name = self._identity(params)
        for tenant in self.tenants.values():
            if self._identity_arn(name) in tenant.resources:
                raise Refusal(
                    400,
                    "BadRequestException",
                    f"Identity {name} is associated with tenant {tenant.name}.",
                )
        del self.identities[name]
        return {}

    # Tenants

    def _tenant(self, params: Dict[str, Any]) -> Tenant:
        tenant = self.tenants.get(params["TenantName"])
        if not tenant:
            raise Refusal(
                404,
                "NotFoundException",
                f"Tenant {params['TenantName']} does not exist.",
            )
        return tenant

    def _create_tenant(self, params: Dict[str, Any]) -> Dict[str, Any]:
        name = params["TenantName"]
        if name in self.tenants:
            raise Refusal(400, "AlreadyExistsException", f"Tenant {name} exists.")
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", name):
            raise Refusal(400, "BadRequestException", "Invalid tenant name")
        number = f"tn-{next(self.numbers):012x}"
        tenant = Tenant(name, number, f"{self.arn}tenant/{name}/{number}")
        self.tenants[name] = tenant
        return self._shown_tenant(tenant)

    @staticmethod
    def _shown_tenant(tenant: Tenant) -> Dict[str, Any]:
        return {
            "TenantName": tenant.name,
            "TenantId": tenant.id,
            "TenantArn": tenant.arn,
            "SendingStatus": tenant.status,
        }

    def _get_tenant(self, params: Dict[str, Any]) -> Dict[str, Any]:
        return {"Tenant": self._shown_tenant(self._tenant(params))}

    def _delete_tenant(self, params: Dict[str, Any]) -> Dict[str, Any]:
        del self.tenants[self._tenant(params).name]
        return {}

    def _create_tenant_resource_association(
        self, params: Dict[str, Any]
    ) -> Dict[str, Any]:
        tenant = self._tenant(params)
        arn = params["ResourceArn"]
        known = {self._identity_arn(name) for name in self.identities}
        known.add(self.arn + "configuration-set/" + self.configuration_set)
        if arn not in known:
            raise Refusal(404, "NotFoundException", f"Resource {arn} does not exist.")
        if arn in tenant.resources:
            raise Refusal(400, "AlreadyExistsException", f"{arn} is associated.")
        tenant.resources.add(arn)
        return {}

    def _delete_tenant_resource_association(
        self, params: Dict[str, Any]
    ) -> Dict[str, Any]:
        tenant = self._tenant(params)
        if params["ResourceArn"] not in tenant.resources:
            raise Refusal(404, "NotFoundException", "No such association.")
        tenant.resources.remove(params["ResourceArn"])
        return {}

    # Mails

    def _sent_today(self) -> int:
        self.sent = [at for at in self.sent if at > time.time() - 86_400]
        return len(self.sent)

    def _send_email(self, params: Dict[str, Any]) -> Dict[str, Any]:
        mail = self._mail(params)
        self._check_account(mail)
        self._check_identities(mail)
        self._check_tenant(mail)
        # What goes to the simulator counts towards no quota
        self.sent += [time.time() for one in mail.recipients if not simulated(one)]
        self.mails = self.mails[1 - KEPT_MAILS :] + [mail]
        return {"MessageId": mail.id}

    def _check_account(self, mail: Mail) -> None:
        if self.account == "suspended":
            raise Refusal(400, "AccountSuspendedException", "Account is suspended")
        if self.account == "paused":
            raise Refusal(
                400,
                "SendingPausedException",
                "Email sending is paused for the account.",
            )
        real = sum(1 for one in mail.recipients if not simulated(one))
        if real and self._sent_today() + real > (200 if self.sandbox else self.quota):
            raise Refusal(
                429, "TooManyRequestsException", "Daily message quota exceeded."
            )

    def _check_identities(self, mail: Mail) -> None:
        wrong = [] if self.verified(_domain(mail.sender)) else [_bare(mail.sender)]
        if self.sandbox:
            wrong += [
                _bare(one)
                for one in mail.recipients
                if not simulated(one) and not self.verified(_domain(one))
            ]
        if wrong:
            raise Refusal(
                400,
                "MessageRejected",
                "Email address is not verified. The following identities failed "
                f"the check in region {self.region.upper()}: {', '.join(wrong)}",
            )

    def _check_tenant(self, mail: Mail) -> None:
        name = mail.configuration_set
        if name and name != self.configuration_set:
            raise Refusal(
                404, "NotFoundException", f"Configuration set <{name}> does not exist."
            )
        if not mail.tenant:
            return
        tenant = self._tenant({"TenantName": mail.tenant})
        needed = {self._identity_arn(_domain(mail.sender))}
        if name:
            needed.add(self.arn + "configuration-set/" + name)
        # Amazon's documentation does not name this error
        if not needed <= tenant.resources:
            raise Refusal(
                400,
                "BadRequestException",
                f"Not associated with tenant {tenant.name}: "
                + ", ".join(sorted(needed - tenant.resources)),
            )
        if tenant.status == "DISABLED":
            raise Refusal(
                400, "SendingPausedException", "Email sending is paused for the tenant."
            )

    def _mail(self, params: Dict[str, Any]) -> Mail:
        simple = params["Content"].get("Simple")
        to = params.get("Destination", {})
        if not simple:
            raise Refusal(501, "NotInTheMock", "only Content.Simple")
        body = simple["Body"]
        files = [self._file(one) for one in simple.get("Attachments", [])]
        tags = {tag["Name"]: tag["Value"] for tag in params.get("EmailTags", [])}
        if not all(
            re.fullmatch(r"[A-Za-z0-9_.@-]{1,256}", text)
            for name, value in tags.items()
            for text in (name.removeprefix("ses:feedback-id-"), value)
        ):
            raise Refusal(400, "BadRequestException", "Invalid message tag")
        mail = Mail(
            id=f"{next(self.numbers):016x}-{int(time.time()):08x}-000000",
            at=time.time(),
            sender=params.get("FromEmailAddress", ""),
            to=to.get("ToAddresses", []),
            cc=to.get("CcAddresses", []),
            bcc=to.get("BccAddresses", []),
            subject=simple["Subject"]["Data"],
            html=body.get("Html", {}).get("Data", ""),
            text=body.get("Text", {}).get("Data", ""),
            attachments=[
                {"name": name, "size": len(data), "base64": base64.b64encode(data)}
                for name, data in files
            ],
            tags=tags,
            tenant=params.get("TenantName", ""),
            configuration_set=params.get("ConfigurationSetName", ""),
            infected=any(EICAR in data for _, data in files),
        )
        for one in mail.attachments:
            one["base64"] = one["base64"].decode()
        self._check_form(mail)
        return mail

    @staticmethod
    def _file(attachment: Dict[str, Any]) -> Any:
        name = attachment["FileName"]
        ending = name.rpartition(".")[2].lower()
        if ending in REFUSED_FILES:
            raise Refusal(
                400, "BadRequestException", f"Unsupported file extension: {ending}"
            )
        return name, base64.b64decode(attachment["RawContent"])

    @staticmethod
    def _check_form(mail: Mail) -> None:
        if not 1 <= len(mail.recipients) <= 50:
            raise Refusal(400, "BadRequestException", "Recipient count is not 1 to 50.")
        for address in [mail.sender] + mail.recipients:
            if not re.fullmatch(
                r"[!-?A-~]{1,64}@([a-zA-Z0-9-]+\.)+[a-zA-Z0-9-]+", _bare(address)
            ):
                raise Refusal(400, "BadRequestException", "Illegal address")
        # As it would be in MIME: base64 with line ends
        size = len(mail.html.encode()) + len(mail.text.encode())
        size += sum(one["size"] for one in mail.attachments)
        if size * 1.37 > MOST_BYTES:
            raise Refusal(400, "MessageRejected", "Message length is more than 40 MB")

    def find(self, mail_id: str) -> Optional[Mail]:
        return next((mail for mail in self.mails if mail.id == mail_id), None)
