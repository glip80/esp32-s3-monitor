#!/bin/sh
# certs.sh — mint the local CA and the two leaves that protect the hub and the
# panels. Everything is generated on this machine; nothing talks to the network.
#
#   tools/certs.sh            create a missing set, keep an existing one
#   tools/certs.sh --force    re-mint the CA and both leaves from scratch
#   tools/certs.sh --dev      mint a 30-day set for local hub work only
#
# Outputs (all git-ignored, every private key is mode 600):
#   backend/certs/ca.crt ca.key hub.crt hub.key board.crt board.key
#   main/net/certs/ca.crt board.crt board.key        (firmware bundle)
#
# --dev writes the same file names under backend/certs-dev/ and
# main/net/certs-dev/. That set is throwaway: the firmware bundles
# main/net/certs/ca.crt, so a dev set is never trusted by a board build and must
# not be copied over those files. The production directories stay untouched.
#
# The CA key stays in backend/certs/ and is never mounted into the hub; compose
# mounts only hub.crt, hub.key and the public ca.crt.
#
# Overrides: HUB_HOST, HUB_IP, BOARD_HOST, BOARD_IP, CA_DAYS, HUB_DAYS,
#            BOARD_DAYS, KEY_BITS, CERT_DIR, FW_CERT_DIR, OPENSSL.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)

# One KEY=value from backend/.env, read without sourcing the file (it holds
# secrets this script has no business evaluating).
dotenv() {
    file=$ROOT/backend/.env
    [ -f "$file" ] || return 1
    line=$(grep -E "^[[:space:]]*$1[[:space:]]*=" "$file" | tail -n 1 || true)
    [ -n "$line" ] || return 1
    value=${line#*=}
    value=$(printf '%s' "$value" | tr -d '\r' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//; s/^"//; s/"$//; s/^'"'"'//; s/'"'"'$//')
    [ -n "$value" ] || return 1
    printf '%s' "$value"
}

HUB_HOST=${HUB_HOST:-$(dotenv HUB_HOST || true)}
HUB_IP=${HUB_IP:-$(dotenv HUB_IP || true)}
BOARD_HOST=${BOARD_HOST:-$(dotenv BOARD_HOST || true)}
BOARD_IP=${BOARD_IP:-$(dotenv BOARD_IP || true)}

HUB_HOST=${HUB_HOST:-ap-mini.local}
HUB_IP=${HUB_IP:-192.168.68.101}
BOARD_HOST=${BOARD_HOST:-esp32-panel.local}
BOARD_IP=${BOARD_IP:-192.168.68.123}

CA_DAYS=${CA_DAYS:-3650}
HUB_DAYS=${HUB_DAYS:-825}
BOARD_DAYS=${BOARD_DAYS:-3650}
KEY_BITS=${KEY_BITS:-2048}

CERT_DIR=${CERT_DIR:-}
FW_CERT_DIR=${FW_CERT_DIR:-}
OPENSSL=${OPENSSL:-openssl}

usage() {
    cat <<'EOF'
tools/certs.sh [--force|--dev]

  (no flag)  create a missing set, keep an existing one
  --force    re-mint the CA and both leaves from scratch
  --dev      mint a 30-day set in certs-dev/, never trusted by the firmware

Writes backend/certs/ (CA, hub and board) and main/net/certs/ (board bundle);
--dev writes backend/certs-dev/ and main/net/certs-dev/ instead.
Override the addresses with HUB_HOST, HUB_IP, BOARD_HOST and BOARD_IP.
EOF
}

mode=create
case "${1:-}" in
    "") ;;
    --force) mode=force ;;
    --dev) mode=dev ;;
    -h|--help) usage; exit 0 ;;
    *)
        echo "certs.sh: unknown argument: $1" >&2
        echo "usage: tools/certs.sh [--force|--dev]" >&2
        exit 2
        ;;
esac

if [ "$#" -gt 1 ]; then
    echo "certs.sh: too many arguments" >&2
    echo "usage: tools/certs.sh [--force|--dev]" >&2
    exit 2
fi

if [ "$mode" = dev ]; then
    CA_DAYS=30
    HUB_DAYS=30
    BOARD_DAYS=30
fi

abs_path() {
    case "$1" in
        /*) path=$1 ;;
        *) path=$PWD/$1 ;;
    esac
    printf '%s' "${path%/}"
}

# A dev set must never overwrite the files the firmware trusts.
if [ "$mode" = dev ]; then
    CERT_DIR=${CERT_DIR:-$ROOT/backend/certs-dev}
    FW_CERT_DIR=${FW_CERT_DIR:-$ROOT/main/net/certs-dev}
    if [ "$(abs_path "$CERT_DIR")" = "$ROOT/backend/certs" ] ||
        [ "$(abs_path "$FW_CERT_DIR")" = "$ROOT/main/net/certs" ]; then
        echo "certs.sh: --dev must not write the production directories" >&2
        echo "  it writes backend/certs-dev/ and main/net/certs-dev/ by default" >&2
        exit 1
    fi
else
    CERT_DIR=${CERT_DIR:-$ROOT/backend/certs}
    FW_CERT_DIR=${FW_CERT_DIR:-$ROOT/main/net/certs}
fi

for name in HUB_HOST HUB_IP BOARD_HOST BOARD_IP; do
    eval "value=\${$name}"
    if [ -z "$value" ]; then
        echo "certs.sh: $name must not be empty" >&2
        exit 1
    fi
done

if ! command -v "$OPENSSL" >/dev/null 2>&1; then
    echo "certs.sh: openssl not found (set OPENSSL to its path)" >&2
    exit 1
fi

umask 077
tmp=$(mktemp -d "${TMPDIR:-/tmp}/panel-hub-certs.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM

# LibreSSL takes the subject from [dn] whenever prompt is "no" and ignores
# -subj, so every certificate gets its own config with its CN in [dn].
write_config() {
    # $1 output file, $2 common name
    cat >"$1" <<EOF
[ req ]
default_bits       = $KEY_BITS
default_md         = sha256
prompt             = no
distinguished_name = dn

[ dn ]
CN = $2

[ v3_ca ]
basicConstraints       = critical, CA:TRUE
keyUsage               = critical, keyCertSign, cRLSign
subjectKeyIdentifier   = hash

[ v3_hub ]
basicConstraints       = critical, CA:FALSE
keyUsage               = critical, digitalSignature, keyEncipherment
extendedKeyUsage       = serverAuth
subjectKeyIdentifier   = hash
authorityKeyIdentifier = keyid, issuer
subjectAltName         = @hub_san

[ hub_san ]
DNS.1 = $HUB_HOST
IP.1  = $HUB_IP

[ v3_board ]
basicConstraints       = critical, CA:FALSE
keyUsage               = critical, digitalSignature, keyEncipherment
extendedKeyUsage       = serverAuth
subjectKeyIdentifier   = hash
authorityKeyIdentifier = keyid, issuer
subjectAltName         = @board_san

[ board_san ]
DNS.1 = $BOARD_HOST
IP.1  = $BOARD_IP
EOF
}

mint_leaf() {
    # $1 name, $2 days, $3 extension section
    write_config "$tmp/$1.cnf" "$(leaf_cn "$1")"
    "$OPENSSL" req -new -newkey "rsa:$KEY_BITS" -nodes -sha256 \
        -config "$tmp/$1.cnf" \
        -keyout "$tmp/$1.key" -out "$tmp/$1.csr"
    "$OPENSSL" x509 -req -sha256 -days "$2" \
        -in "$tmp/$1.csr" -CA "$tmp/ca.crt" -CAkey "$tmp/ca.key" \
        -CAcreateserial -CAserial "$tmp/ca.srl" \
        -extfile "$tmp/$1.cnf" -extensions "$3" \
        -out "$tmp/$1.crt"
}

leaf_cn() {
    case "$1" in
        hub) printf '%s' "$HUB_HOST" ;;
        board) printf '%s' "$BOARD_HOST" ;;
        *) echo "certs.sh: unknown leaf: $1" >&2; exit 1 ;;
    esac
}

mint_all() {
    echo "minting CA (${CA_DAYS}d), hub leaf (${HUB_DAYS}d) and board leaf (${BOARD_DAYS}d)"
    write_config "$tmp/ca.cnf" "panel-hub local CA"
    "$OPENSSL" req -x509 -newkey "rsa:$KEY_BITS" -nodes -sha256 -days "$CA_DAYS" \
        -config "$tmp/ca.cnf" -extensions v3_ca \
        -keyout "$tmp/ca.key" -out "$tmp/ca.crt"
    mint_leaf hub "$HUB_DAYS" v3_hub
    mint_leaf board "$BOARD_DAYS" v3_board
    "$OPENSSL" verify -CAfile "$tmp/ca.crt" "$tmp/hub.crt" "$tmp/board.crt" >/dev/null
}

install_firmware() {
    # $1 directory holding ca.crt, board.crt and board.key
    install -d -m 755 "$FW_CERT_DIR"
    install -m 644 "$1/ca.crt" "$FW_CERT_DIR/ca.crt"
    install -m 644 "$1/board.crt" "$FW_CERT_DIR/board.crt"
    install -m 600 "$1/board.key" "$FW_CERT_DIR/board.key"
}

san() {
    # The certificate's own SAN line, so a reused set shows what it really holds.
    "$OPENSSL" x509 -noout -text -in "$1" |
        awk '/Subject Alternative Name/ { getline; sub(/^ +/, ""); print; exit }'
}

summary() {
    for leaf in ca hub board; do
        printf '  %-5s %s  until %s\n' "$leaf" \
            "$("$OPENSSL" x509 -noout -subject -in "$CERT_DIR/$leaf.crt" | sed 's/^subject= *//')" \
            "$("$OPENSSL" x509 -noout -enddate -in "$CERT_DIR/$leaf.crt" | sed 's/^notAfter=//')"
        if [ "$leaf" != ca ]; then
            printf '        %s\n' "$(san "$CERT_DIR/$leaf.crt")"
        fi
    done
    if [ "$mode" = dev ]; then
        echo "  dev copies in $FW_CERT_DIR (not trusted by the firmware)"
    else
        echo "  firmware copies in $FW_CERT_DIR"
    fi
}

complete=1
for f in ca.crt ca.key hub.crt hub.key board.crt board.key; do
    if [ ! -s "$CERT_DIR/$f" ]; then
        complete=0
    fi
done

if [ "$mode" = create ] && [ "$complete" = 1 ]; then
    echo "using existing certificates in $CERT_DIR (--force re-mints)"
    install_firmware "$CERT_DIR"
    summary
    exit 0
fi

if [ "$mode" = create ] && [ -n "$(find "$CERT_DIR" -mindepth 1 -maxdepth 1 -print -quit 2>/dev/null)" ]; then
    echo "certs.sh: incomplete certificate set in $CERT_DIR" >&2
    echo "  rerun 'tools/certs.sh --force' to re-mint it" >&2
    exit 1
fi

mint_all

install -d -m 755 "$CERT_DIR"
install -m 600 "$tmp/ca.key" "$CERT_DIR/ca.key"
install -m 644 "$tmp/ca.crt" "$CERT_DIR/ca.crt"
install -m 600 "$tmp/hub.key" "$CERT_DIR/hub.key"
install -m 644 "$tmp/hub.crt" "$CERT_DIR/hub.crt"
install -m 600 "$tmp/board.key" "$CERT_DIR/board.key"
install -m 644 "$tmp/board.crt" "$CERT_DIR/board.crt"
install_firmware "$CERT_DIR"

echo "wrote certificates to $CERT_DIR"
if [ "$mode" = dev ]; then
    echo "dev set: expires in 30 days and is NOT trusted by the firmware" >&2
    echo "dev set: $ROOT/backend/certs and $ROOT/main/net/certs are untouched;" >&2
    echo "         do not copy these files into a board build" >&2
fi
summary
