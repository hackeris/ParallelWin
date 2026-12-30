"""Fetch version-locked inputs for the D3D12 driver and its sample programs."""

import hashlib
import http.client
from pathlib import Path
import sys
import tempfile
import time
import urllib.error
import urllib.request


def verified_file(path, url, sha256, *, local=None, source=False):
    """Trust only checked bytes. An explicit local input never falls back to a download."""
    if local is None and path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest() == sha256:
        return path
    if local is not None:
        data = local.read_bytes()
    else:
        for attempt in range(4):
            try:
                with urllib.request.urlopen(url, timeout=120) as response:
                    data = response.read()
                break
            except (OSError, http.client.HTTPException) as error:
                if isinstance(error, urllib.error.HTTPError) and error.code not in (408, 429, 500, 502, 503, 504):
                    raise
                if attempt == 3:
                    raise
                print(f"Retrying {path.name} after {error}", file=sys.stderr)
                time.sleep(2 ** attempt)
    if source:
        data = data.replace(b"\r\n", b"\n")
    if hashlib.sha256(data).hexdigest() != sha256:
        raise SystemExit(f"SHA-256 mismatch for {local or url}")
    if local == path and not source:
        return path
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=path.parent) as directory:
        temporary = Path(directory) / path.name
        temporary.write_bytes(data)
        temporary.replace(path)
    return path
