"""Runs the mock until Ctrl-C: python -m mock_aws --mail-server <canister id>"""

import argparse

from . import access
from .server import Mock


def main() -> None:
    """Reads the options, prints what to give the canister, and serves"""
    parser = argparse.ArgumentParser(prog="mock_aws", description=__doc__)
    parser.add_argument("--port", type=int, default=8580)
    parser.add_argument(
        "--mail-server",
        default="",
        help="the canister id that each domain's file names",
    )
    parser.add_argument(
        "--envelope", choices=["raw", "sns", "eventbridge"], default="sns"
    )
    options = parser.parse_args()
    mock = Mock(options.port, envelope=options.envelope)
    if options.mail_server:
        mock.change(sites={"*": options.mail_server})
    print(f"The mock of AWS: {mock.url}/")
    print(f"  region {mock.region}, account {mock.account}")
    print(f"  configuration set {mock.ses.configuration_set}")
    print(f"  queue {mock.queue.path.rpartition('/')[2]}")
    print(f"  key {access.KEY_ID} with secret {access.SECRET}")
    print("It runs until Ctrl-C.", flush=True)
    try:
        mock.server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
