#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Generate the TB375FC root-policy owner key (RSA-3072, e=65537) and install its public half.
#
# The private key NEVER enters this repository, CI or any artifact: it is written to
# ${UNIXNU_OWNER_KEY_DIR:-/media/ep/unixnu-build/keys}/owner.key with mode 0600. Only the
# public key is committed as package/root-key/owner-public.pem, which
# scripts/build-tb375fc-storage.py turns into the 395-byte `verified_root_key[]` anchor
# compiled into the kernel. Replacing the PEM therefore invalidates every previously built
# kernel: the kernel must be rebuilt after running this script.
#
# Usage: scripts/gen-owner-key.sh [--force]
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(dirname "$here")"
keydir="${UNIXNU_OWNER_KEY_DIR:-/media/ep/unixnu-build/keys}"
private="${keydir}/owner.key"
public="${repo}/package/root-key/owner-public.pem"
force=0

for arg in "$@"; do
  case "$arg" in
    --force) force=1 ;;
    -h|--help) sed -n '2,12p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "unknown argument: $arg" >&2; exit 2 ;;
  esac
done

command -v openssl >/dev/null || { echo "openssl is required" >&2; exit 2; }

mkdir -p "$keydir"
chmod 700 "$keydir"

if [ -e "$private" ] && [ "$force" -ne 1 ]; then
  echo "refusing to overwrite the existing owner private key: $private" >&2
  echo "pass --force only if you really want to invalidate every signed policy and kernel" >&2
  exit 3
fi

umask 077
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$private" 2>/dev/null
chmod 600 "$private"
openssl pkey -in "$private" -pubout -out "$public" 2>/dev/null
chmod 644 "$public"

# The anchor builder (kits/VerifiedRoot/tools/manifest.py::public_anchor) requires
# RSA-3072 with e=65537; fail here rather than at kernel build time.
openssl rsa -pubin -in "$public" -text -noout | grep -qE '(Exponent|exponent): 65537\b' \
  || { echo "generated key does not use exponent 65537" >&2; exit 4; }
modulus="$(openssl rsa -pubin -in "$public" -modulus -noout | tr -d '\r\n')"
bits=$(( (${#modulus} - 8) * 4 ))
[ "$bits" -eq 3072 ] || { echo "generated key is $bits bits, expected 3072" >&2; exit 4; }

cat <<EOF
owner private key : $private (mode 0600, keep it out of the repository, CI and artifacts)
owner public key  : $public
modulus bits      : $bits, exponent 65537

Next:
  1. back up $private offline; losing it makes every committed policy unverifiable
  2. rebuild the kernel (scripts/build-tb375fc-storage.py embeds the new anchor)
  3. sign the three windows with scripts/sign-root-policies.py
EOF
