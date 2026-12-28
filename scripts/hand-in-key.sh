#!/usr/bin/env bash
# Hands a key to Amazon to the sending canister. The secret is typed or pasted
# at the keyboard and goes through a pipe: it is in no file, no command line and
# no shell history.
#
#   scripts/hand-in-key.sh <canister id> <identity> [network]
set -euo pipefail
set +x # never print the secret

canister=${1:?the canister id} identity=${2:?the identity} network=${3:-ic}
[ -t 0 ] || { echo "run it in a terminal, by hand" >&2; exit 1; }
read -rp "Access key ID: " id
read -rsp "Secret access key (not shown): " secret
echo
[[ $id =~ ^[A-Z0-9]{16,128}$ ]] || { echo "that is no access key ID" >&2; exit 1; }
[[ $secret =~ ^[A-Za-z0-9/+=]{30,128}$ ]] || { echo "that is no secret access key" >&2; exit 1; }
# printf is a part of the shell, so no other program sees its arguments
printf '(record { access_key_id = "%s"; secret_access_key = "%s" })' "$id" "$secret" |
  icp canister call "$canister" set_key --args-file /dev/stdin --network "$network" --identity "$identity"
