#!/usr/bin/env python3
"""Sign / verify a Lumi OS app image for over-the-air updates.

  sign:    python3 scripts/sign_ota.py --key ota-p256.pem app.bin          -> prints the base64 signature
  verify:  python3 scripts/sign_ota.py --verify --pub main/ota_key.h --sig <b64> app.bin

The signature is ECDSA P-256 over the SHA-256 of the whole file, DER encoded, base64. The server puts it in the OTA
answer as "firmware": {"version", "url", "sig"}. --pub takes the firmware's main/ota_key.h or a PEM public/private key.
"""
import argparse
import base64
import re
import sys

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec


def load_public(path):
    data = open(path, "rb").read()
    if path.endswith(".h"):
        body = data.decode().split("kOtaPublicKey", 1)[1]
        body = body.split("{", 1)[1].split("}", 1)[0]
        raw = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", body))
        if len(raw) != 65 or raw[0] != 4:
            sys.exit("ota_key.h: expected a 65-byte uncompressed P-256 point")
        return ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), raw)
    if b"PRIVATE KEY" in data:
        return serialization.load_pem_private_key(data, None).public_key()
    return serialization.load_pem_public_key(data)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("--key", help="private key (PEM) to sign with")
    ap.add_argument("--verify", action="store_true")
    ap.add_argument("--pub", help="public key: main/ota_key.h or PEM (for --verify)")
    ap.add_argument("--sig", help="base64 signature to check (for --verify)")
    a = ap.parse_args()
    image = open(a.image, "rb").read()
    if a.verify:
        if not a.pub or not a.sig:
            ap.error("--verify needs --pub and --sig")
        try:
            load_public(a.pub).verify(base64.b64decode(a.sig, validate=True), image, ec.ECDSA(hashes.SHA256()))
        except (InvalidSignature, ValueError) as e:
            print("BAD signature" + (f" ({e})" if str(e) else ""), file=sys.stderr)
            return 1
        print("signature OK")
        return 0
    if not a.key:
        ap.error("--key is required to sign")
    key = serialization.load_pem_private_key(open(a.key, "rb").read(), None)
    if not isinstance(key, ec.EllipticCurvePrivateKey) or key.curve.name != "secp256r1":
        sys.exit("key must be an ECDSA P-256 private key")
    print(base64.b64encode(key.sign(image, ec.ECDSA(hashes.SHA256()))).decode())
    return 0


if __name__ == "__main__":
    sys.exit(main())
