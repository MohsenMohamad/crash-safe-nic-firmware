"""Installs everything that tools/versions.toml lists. Runs while the image is built."""

import hashlib
import os
import subprocess
import sys
import tempfile
import tomllib
import urllib.request
from pathlib import Path


def install_files(entries: list[dict[str, object]]) -> None:
    for entry in entries:
        with urllib.request.urlopen(str(entry["url"]), timeout=120) as reply:
            content = reply.read()
        digest = hashlib.sha256(content).hexdigest()
        if digest != entry["sha256"]:
            sys.exit(f"{entry['url']}: expected SHA-256 {entry['sha256']}, got {digest}")
        path = Path(str(entry["path"]))
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
        path.chmod(int(str(entry["mode"])))


def main() -> None:
    versions = tomllib.loads(Path(sys.argv[1]).read_text())
    packages = [f"{name}={version}" for name, version in versions["apt"].items()]
    subprocess.run(["apt-get", "install", "-y", "--no-install-recommends", *packages], check=True)

    with tempfile.NamedTemporaryFile("w", suffix=".txt") as requirements:
        for name, pin in versions["pypi"].items():
            requirements.write(f"{name}=={pin['version']} --hash=sha256:{pin['sha256']}\n")
        requirements.flush()
        command = ["python3", "-m", "pip", "install", "--no-cache-dir", "--break-system-packages"]
        command += ["--no-deps", "--only-binary=:all:", "--require-hashes", "-r", requirements.name]
        subprocess.run(
            command, check=True, env=os.environ | {"PIP_CERT": os.environ["SSL_CERT_FILE"]}
        )

    install_files(versions["files"])


if __name__ == "__main__":
    main()
