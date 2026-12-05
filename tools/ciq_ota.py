#!/usr/bin/env python3
"""Local CylinderIQ S3/C6 research OTA client. No automatic activation or confirmation."""
import argparse
import getpass
import hashlib
import hmac
import json
import struct
import urllib.error
import urllib.request
from pathlib import Path

def request(base, route, body=None, headers=None):
    req = urllib.request.Request(base + "/api/v1/ota/" + route,
                                 data=body, headers=headers or {})
    # Local research network only; authentication protects firmware integrity,
    # not HTTP confidentiality. Reject redirects so credentials stay local.
    class NoRedirect(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, *args, **kwargs):
            return None
    with urllib.request.build_opener(NoRedirect()).open(req, timeout=190) as res:
        return json.load(res)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("action", choices=["status", "upload", "activate", "confirm", "discard"])
    p.add_argument("image", nargs="?", type=Path)
    p.add_argument("--base", default="http://192.168.4.1")
    p.add_argument("--target", choices=["s3", "c6"], default="s3")
    args = p.parse_args()
    base = args.base.rstrip("/")
    prefix = "" if args.target == "s3" else "c6/"
    status = request(base, prefix + "status")
    if status.get("target") != "ciq-" + args.target:
        raise SystemExit("Wrong device target")
    if args.action == "status":
        print(json.dumps(status, indent=2))
        return
    if not status.get("ready"):
        raise SystemExit("OTA is not ready")
    if args.action == "upload":
        if not args.image:
            p.error("upload requires a firmware.bin path")
        length = args.image.stat().st_size
        if length < 256 or length > int(status["max_bytes"]):
            raise SystemExit("Image size outside inactive-slot capacity")
        body = args.image.read_bytes()
        if len(body) != length:
            raise SystemExit("File changed while reading")
        digest = hashlib.sha256(body).digest()
        print(f"Image: {args.image.name}, {length} bytes, SHA256 {digest.hex()}")
    else:
        if args.image:
            p.error("image is only accepted for upload")
        body = b""
        if args.action == "confirm":
            if not status.get("trial_pending"):
                raise SystemExit("No pending trial to confirm")
            print("Confirm only after checking sensor acquisition, archives and communications.")
            length, digest = 0, bytes(32)
        else:
            if not status.get("staged") and not (args.action == "discard" and status.get("active")):
                raise SystemExit("No staged image or discardable transfer")
            length = int(status["staged_bytes"])
            digest = bytes.fromhex(status["staged_sha256"])
            print(f"Staged image: {length} bytes, SHA256 {digest.hex()}")
        confirmation = f"{args.action.upper()} {args.target.upper()}"
        if input(f"Type {confirmation} to proceed: ") != confirmation:
            raise SystemExit("Cancelled")
    try:
        key = bytes.fromhex(getpass.getpass("Device maintenance key (hex): "))
    except ValueError:
        raise SystemExit("Invalid hex key")
    if len(key) != 32:
        raise SystemExit("Maintenance key must be 32 bytes")
    challenge = bytes.fromhex(status["challenge"])
    if len(challenge) != 16 or len(digest) != 32:
        raise SystemExit("Invalid device status")
    action_id = {"upload": 1, "activate": 2, "confirm": 3, "discard": 4}[args.action]
    if args.target == "c6":
        action_id += 10
    mac = hmac.new(key, b"CIQOTA1" + bytes([action_id]) + challenge +
                   struct.pack("<Q", length) + digest, hashlib.sha256).hexdigest()
    headers = {"X-CIQ-Auth": mac, "X-CIQ-SHA256": digest.hex(),
               "Content-Type": "application/octet-stream"}
    try:
        print(json.dumps(request(base, prefix + args.action, body, headers), indent=2))
    except urllib.error.HTTPError as exc:
        raise SystemExit(f"HTTP {exc.code}: {exc.read(4096).decode(errors='replace')}")
    except urllib.error.URLError as exc:
        raise SystemExit(f"Transport interrupted: {exc}; inspect status before retrying")

if __name__ == "__main__":
    main()
