"""
Generates StickPlayer's certificates.h with the RIGHT root certificates,
by asking Spotify's servers directly which chain they use.

How to use (on your computer), from the project folder:
    cd src
    python3 ../tools/generate_certificates.py

Creates (or replaces) certificates.h in the folder you are in.
Needs Python 3.13+.
"""

import os
import socket
import ssl
import tempfile

SERVERS = [
    "accounts.spotify.com",  # tokens
    "api.spotify.com",       # now playing / commands
    "i.scdn.co",             # album covers
]


def der_of(cert):
    """get_verified_chain may return bytes (DER) or Certificate objects."""
    if isinstance(cert, (bytes, bytearray)):
        return bytes(cert)
    return cert.public_bytes(ssl._ssl.ENCODING_DER)


def name_of(pem):
    """Reads the certificate's Common Name, just to show it on screen."""
    with tempfile.NamedTemporaryFile("w", suffix=".pem", delete=False) as f:
        f.write(pem)
        path = f.name
    try:
        info = ssl._ssl._test_decode_cert(path)
        for rdn in info.get("subject", ()):
            for key, value in rdn:
                if key == "commonName":
                    return value
        return "(no name)"
    finally:
        os.remove(path)


ctx = ssl.create_default_context()
roots = {}  # pem -> name

for host in SERVERS:
    with socket.create_connection((host, 443), timeout=10) as s:
        with ctx.wrap_socket(s, server_hostname=host) as ss:
            chain = ss.get_verified_chain()
    root_pem = ssl.DER_cert_to_PEM_cert(der_of(chain[-1]))
    name = name_of(root_pem)
    roots[root_pem] = name
    print(f"{host:22} -> root: {name}")

lines = [
    "// Generated automatically by generate_certificates.py\n",
    "// Root certificates used by Spotify servers.\n",
    "#pragma once\n\n",
    "const char ROOT_CAS[] PROGMEM =\n",
]
for pem, name in roots.items():
    lines.append(f"// {name}\n")
    for l in pem.strip().splitlines():
        lines.append(f'"{l}\\n"\n')
lines.append(";\n")

with open("certificates.h", "w") as f:
    f.writelines(lines)

print(f"\nOK: certificates.h created in {os.getcwd()} with {len(roots)} root certificate(s).")
