"""
Gera o certificados.h do StickPlayer com os certificados raiz CERTOS,
perguntando diretamente aos servidores do Spotify qual e a cadeia deles.

Como usar (no computador), a partir da pasta do projeto:
    cd src
    python3 ../ferramentas/gerar_certificados.py

Cria (ou substitui) o ficheiro certificados.h na pasta onde estiveres.
Precisa de Python 3.13+.
"""

import os
import socket
import ssl
import tempfile

SERVIDORES = [
    "accounts.spotify.com",  # tokens
    "api.spotify.com",       # musica a tocar / comandos
    "i.scdn.co",             # capas dos albuns
]


def der_de(cert):
    """get_verified_chain pode devolver bytes (DER) ou objetos Certificate."""
    if isinstance(cert, (bytes, bytearray)):
        return bytes(cert)
    return cert.public_bytes(ssl._ssl.ENCODING_DER)


def nome_de(pem):
    """Le o 'Common Name' do certificado, so para mostrar no ecra."""
    with tempfile.NamedTemporaryFile("w", suffix=".pem", delete=False) as f:
        f.write(pem)
        caminho = f.name
    try:
        info = ssl._ssl._test_decode_cert(caminho)
        for rdn in info.get("subject", ()):
            for chave, valor in rdn:
                if chave == "commonName":
                    return valor
        return "(sem nome)"
    finally:
        os.remove(caminho)


ctx = ssl.create_default_context()
raizes = {}  # pem -> nome

for host in SERVIDORES:
    with socket.create_connection((host, 443), timeout=10) as s:
        with ctx.wrap_socket(s, server_hostname=host) as ss:
            cadeia = ss.get_verified_chain()
    raiz_pem = ssl.DER_cert_to_PEM_cert(der_de(cadeia[-1]))
    nome = nome_de(raiz_pem)
    raizes[raiz_pem] = nome
    print(f"{host:22} -> raiz: {nome}")

linhas = [
    "// Gerado automaticamente por gerar_certificados.py\n",
    "// Certificados raiz usados pelos servidores do Spotify.\n",
    "#pragma once\n\n",
    "const char RAIZES_CA[] PROGMEM =\n",
]
for pem, nome in raizes.items():
    linhas.append(f"// {nome}\n")
    for l in pem.strip().splitlines():
        linhas.append(f'"{l}\\n"\n')
linhas.append(";\n")

with open("certificados.h", "w") as f:
    f.writelines(linhas)

print(f"\nOK: certificados.h criado em {os.getcwd()} com {len(raizes)} certificado(s) raiz.")
