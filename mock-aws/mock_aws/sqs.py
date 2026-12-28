"""The queue with Amazon's reports: a message that was received stays hidden for
a while, and comes back unless it is deleted"""

# pylint: disable=missing-function-docstring

import hashlib
import itertools
import time
from dataclasses import dataclass, field
from typing import Any, Dict, List, Set

from .model import Call, Refusal

NUMBERS = itertools.count(1)


@dataclass
class Message:
    """One report"""

    body: str
    visible_at: float
    id: str = field(default_factory=lambda: f"message-{next(NUMBERS)}")
    receipt: str = ""


class Queue:
    """One standard queue"""

    def __init__(self, account: str, name: str, hidden_seconds: float = 120) -> None:
        self.path = f"/{account}/{name}"
        self.hidden_seconds = hidden_seconds
        self.messages: List[Message] = []
        self.receipts: Set[str] = set()  # all that were ever given out

    def put(self, body: str, delay: float = 0) -> None:
        self.messages.append(Message(body, time.time() + delay))

    def answer(self, call: Call) -> Dict[str, Any]:
        if not call.params["QueueUrl"].endswith(".amazonaws.com" + self.path):
            raise Refusal(
                400, "QueueDoesNotExist", "The specified queue does not exist."
            )
        if call.operation == "ReceiveMessage":
            return self._receive(call.params)
        if call.operation == "DeleteMessageBatch":
            return self._delete(call.params["Entries"])
        raise Refusal(501, "NotInTheMock", call.operation)

    def _receive(self, params: Dict[str, Any]) -> Dict[str, Any]:
        most = params.get("MaxNumberOfMessages", 1)
        if not 1 <= most <= 10:
            raise Refusal(400, "InvalidParameterValue", "MaxNumberOfMessages")
        now = time.time()
        out = []
        for message in [m for m in self.messages if m.visible_at <= now][:most]:
            message.visible_at = now + params.get(
                "VisibilityTimeout", self.hidden_seconds
            )
            message.receipt = f"receipt-{next(NUMBERS)}"
            self.receipts.add(message.receipt)
            out.append(
                {
                    "MessageId": message.id,
                    "ReceiptHandle": message.receipt,
                    "MD5OfBody": hashlib.md5(message.body.encode()).hexdigest(),
                    "Body": message.body,
                }
            )
        return {"Messages": out} if out else {}

    def _delete(self, entries: List[Dict[str, str]]) -> Dict[str, Any]:
        ids = [entry["Id"] for entry in entries]
        if not entries:
            raise Refusal(400, "EmptyBatchRequest", "")
        if len(entries) > 10:
            raise Refusal(400, "TooManyEntriesInBatchRequest", "")
        if len(set(ids)) != len(ids):
            raise Refusal(400, "BatchEntryIdsNotDistinct", "")
        good = [one for one in entries if one["ReceiptHandle"] in self.receipts]
        receipts = {one["ReceiptHandle"] for one in good}
        self.messages = [m for m in self.messages if m.receipt not in receipts]
        return {
            "Successful": [{"Id": one["Id"]} for one in good],
            "Failed": [
                {"Id": one["Id"], "Code": "ReceiptHandleIsInvalid", "SenderFault": True}
                for one in entries
                if one not in good
            ],
        }
