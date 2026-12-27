"""The certificates of the setup's downloads (libs.py, and spec.py through prepare.py), and the event lines libs.py prints.

Why: the package's Python has no certificates of its own (python-build-standalone ships no certifi), and the system's store may be
empty to it, unreadable, or miss an issuer (issues #102, #456 and #853).

Usage: imported (`from certs import ssl_context`).
"""

import os
import ssl
import sys
from pathlib import Path

FETCH_TIMEOUT = 30  # s


def emit(*words: object) -> None:
    print(*words, flush=True)


def ca_file() -> str | None:
    """pip's bundled CA file when the system's store is empty to this Python, else None (python-build-standalone
    ships no certifi; a minimal Linux running the AppImage may have no /etc/ssl, and NixOS keeps its bundle where this
    OpenSSL does not look, issue #102; a Windows certificate store with a certificate Python cannot read raises
    OSError "invalid ASN1 tag" when the context is made, issue #456, and counts as empty)."""
    ca = os.environ.get("SSL_CERT_FILE")
    if ca and Path(ca).is_file():
        return None
    try:
        if ssl.create_default_context().cert_store_stats().get("x509_ca"):
            return None
    except OSError:
        pass
    return bundled_ca()


def bundled_ca() -> str | None:
    """pip's bundled CA file (certifi) in this Python, None without one."""
    for pat in (
        "lib*/python3*/site-packages/pip/_vendor/certifi/cacert.pem",
        "Lib/site-packages/pip/_vendor/certifi/cacert.pem",
    ):
        for pem in Path(sys.prefix).glob(pat):
            return str(pem)
    return None


def ssl_context() -> ssl.SSLContext:
    """The system's CA store with pip's bundled roots added; pip's alone when the system's cannot be read (#456).

    Added, not only a fallback for an empty store (issue #853): Windows keeps few roots and fetches the others when a
    chain needs them, which Python's ssl cannot ask for, so a store with roots can still miss GitHub's issuer
    ("unable to get local issuer certificate") and the update check failed on every start."""
    pem = bundled_ca()
    try:
        ctx = ssl.create_default_context()
    except OSError:
        return ssl.create_default_context(cafile=pem)
    if pem:
        ctx.load_verify_locations(cafile=pem)
    return ctx
