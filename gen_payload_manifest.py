#!/usr/bin/env python3
"""gen_payload_manifest.py — hardening step 4 (Aether brief W1).

Generates the build-time SHA-256 manifest of the APK's engine
payload: every file under apk-app/app/src/main/assets/iroh/,
hashed and listed in payload-manifest.sha256, which is written
to the assets ROOT (assets/payload-manifest.sha256) — outside
the tree it describes, so the manifest is not itself up for
verification.

At startup the app (MainActivity.verifyPayloadTree, both
variants) verifies the extracted payload tree in filesDir/iroh
against this manifest on every launch and fails closed on any
missing, altered or extra file. The manifest ships inside the
signed APK, so its trust root is the APK signature; the old
setup-version.txt marker is only a cache hint for skipping the
first-run copy and is no longer trusted as an integrity check.

Format (sha256sum-shaped, one file per line, paths sorted,
forward slashes, LF endings):

    # IrohRedux payload manifest — generated at build time by
    # gen_payload_manifest.py; do not edit by hand.
    # files: N
    <64-hex-lowercase> <path/relative/to/assets/iroh>

build_apk.sh runs this before assembling the APK, so the
manifest in any built APK always matches the assets tree zipped
into that same APK. Run by hand after re-staging a payload
(stage_payload.sh) if you want the source tree's copy current:

    python3 gen_payload_manifest.py
"""

import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.join(HERE, "apk-app", "app", "src", "main", "assets")
PAYLOAD = os.path.join(ASSETS, "iroh")
OUT = os.path.join(ASSETS, "payload-manifest.sha256")


def main():
    # GEN-01 (27 Dec 2026 audit): a missing payload dir used to
    # produce a valid-looking "# files: 0" manifest and exit 0,
    # silently overwriting the good manifest next to it. The
    # payload is a staging product (stage_payload.sh); if it is
    # not there, that is a build error, not an empty payload.
    if not os.path.isdir(PAYLOAD):
        print("error: payload dir not found: %s" % PAYLOAD, file=sys.stderr)
        print("stage the payload first (stage_payload.sh), then re-run.",
              file=sys.stderr)
        return 1
    entries = []
    for dirpath, dirnames, filenames in os.walk(PAYLOAD):
        dirnames.sort()
        for name in sorted(filenames):
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, PAYLOAD).replace(os.sep, "/")
            h = hashlib.sha256()
            with open(full, "rb") as f:
                for chunk in iter(lambda: f.read(65536), b""):
                    h.update(chunk)
            entries.append((rel, h.hexdigest()))
    if not entries:
        print("error: payload dir is empty: %s" % PAYLOAD, file=sys.stderr)
        return 1
    entries.sort()
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write("# IrohRedux payload manifest - generated at build time by\n")
        f.write("# gen_payload_manifest.py; do not edit by hand.\n")
        f.write("# files: %d\n" % len(entries))
        for rel, hexdigest in entries:
            f.write("%s %s\n" % (hexdigest, rel))
    print("wrote %s (%d files)" % (OUT, len(entries)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
