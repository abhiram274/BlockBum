#!/usr/bin/env python3
"""Generate a CycloneDX 1.5 Software Bill of Materials (SBOM) for BlockBum."""
import datetime
import hashlib
import json
import pathlib
import uuid


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> None:
    root = pathlib.Path(__file__).resolve().parents[2]
    components = [
        {
            "type": "library",
            "name": "monocypher",
            "version": "4.0.2",
            "licenses": [{"license": {"id": "CC0-1.0"}}],
            "purl": "pkg:generic/monocypher@4.0.2",
            "hashes": [
                {
                    "alg": "SHA-256",
                    "content": sha256_file(root / "src/crypto/third_party/monocypher/monocypher.c"),
                }
            ],
        },
        {
            "type": "library",
            "name": "picosha2",
            "version": "1.0.1",
            "licenses": [{"license": {"id": "MIT"}}],
            "purl": "pkg:github/okdshin/PicoSHA2@v1.0.1",
        },
        {
            "type": "library",
            "name": "googletest",
            "version": "1.14.0",
            "scope": "optional",
            "licenses": [{"license": {"id": "BSD-3-Clause"}}],
            "purl": "pkg:github/google/googletest@v1.14.0",
        },
    ]

    desktop_pkg = root / "client/desktop/package.json"
    if desktop_pkg.exists():
        pkg = json.loads(desktop_pkg.read_text(encoding="utf-8"))
        for dep, ver in pkg.get("dependencies", {}).items():
            components.append(
                {
                    "type": "library",
                    "name": dep,
                    "version": ver.lstrip("^~"),
                    "purl": f"pkg:npm/{dep}@{ver.lstrip('^~')}",
                }
            )

    sbom = {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "serialNumber": f"urn:uuid:{uuid.uuid4()}",
        "version": 1,
        "metadata": {
            "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(),
            "component": {
                "type": "application",
                "name": "BlockBum",
                "version": "0.2.0",
            },
        },
        "components": components,
    }

    out = root / "release/sbom.cdx.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(sbom, indent=2) + "\n", encoding="utf-8")
    print(f"[SBOM] Generated {out} with {len(components)} components")


if __name__ == "__main__":
    main()
