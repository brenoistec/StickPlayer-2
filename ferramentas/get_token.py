"""
Obter o refresh token do Spotify para o StickPlayer (M5StickS3).
Versao 2: usa PKCE, por isso NAO precisa do Client Secret.

Como usar (no computador, NAO no Stick), a partir da pasta do projeto:
    python3 ferramentas/get_token.py

O script:
  1. pede so o Client ID;
  2. abre o browser na pagina de autorizacao do Spotify;
  3. recebe o codigo em http://127.0.0.1:8888/callback;
  4. troca o codigo por tokens e mostra o REFRESH TOKEN.

So usa a biblioteca padrao do Python (nao e preciso pip install).
"""

import base64
import hashlib
import http.server
import json
import secrets
import urllib.error
import urllib.parse
import urllib.request
import webbrowser

REDIRECT_URI = "http://127.0.0.1:8888/callback"  # igual ao registado no Dashboard
SCOPES = " ".join([
    "user-read-currently-playing",   # ver a musica que esta a tocar
    "user-read-playback-state",      # ver estado (pausa, volume, dispositivo)
    "user-modify-playback-state",    # play/pausa/proxima (precisa de Premium)
])

client_id = input("Client ID: ").strip()

# PKCE: em vez do secret, criamos um "segredo de uso unico" (verifier)
# e enviamos ao Spotify apenas o hash dele (challenge).
code_verifier = secrets.token_urlsafe(64)
code_challenge = base64.urlsafe_b64encode(
    hashlib.sha256(code_verifier.encode()).digest()
).decode().rstrip("=")

state = secrets.token_urlsafe(16)  # protege contra respostas forjadas
auth_url = "https://accounts.spotify.com/authorize?" + urllib.parse.urlencode({
    "client_id": client_id,
    "response_type": "code",
    "redirect_uri": REDIRECT_URI,
    "scope": SCOPES,
    "state": state,
    "code_challenge_method": "S256",
    "code_challenge": code_challenge,
})

result = {}


class CallbackHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path != "/callback":
            self.send_response(404)
            self.end_headers()
            return
        params = urllib.parse.parse_qs(parsed.query)
        result["code"] = params.get("code", [None])[0]
        result["state"] = params.get("state", [None])[0]
        result["error"] = params.get("error", [None])[0]
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.end_headers()
        self.wfile.write("<h2>Pronto! Podes fechar esta janela e voltar ao terminal.</h2>".encode())

    def log_message(self, *args):
        pass  # sem lixo no terminal


print("\nA abrir o browser para autorizares a app...")
print("Se nao abrir sozinho, copia este link para o browser:\n" + auth_url + "\n")
webbrowser.open(auth_url)

server = http.server.HTTPServer(("127.0.0.1", 8888), CallbackHandler)
server.handle_request()  # espera por um unico pedido (o callback)
server.server_close()

if result.get("error"):
    raise SystemExit(f"Autorizacao recusada: {result['error']}")
if result.get("state") != state:
    raise SystemExit("O 'state' nao bate certo. Tenta outra vez.")

# Trocar o codigo por tokens (com o verifier em vez do secret)
req = urllib.request.Request(
    "https://accounts.spotify.com/api/token",
    data=urllib.parse.urlencode({
        "grant_type": "authorization_code",
        "code": result["code"],
        "redirect_uri": REDIRECT_URI,
        "client_id": client_id,
        "code_verifier": code_verifier,
    }).encode(),
    headers={"Content-Type": "application/x-www-form-urlencoded"},
)
try:
    with urllib.request.urlopen(req) as resp:
        tokens = json.load(resp)
except urllib.error.HTTPError as e:
    raise SystemExit(f"Erro {e.code}: {e.read().decode()}")

print("\n=== SUCESSO ===")
print("Scopes concedidos:", tokens.get("scope"))
print("\nREFRESH TOKEN (guarda-o, e privado como uma palavra-passe):\n")
print(tokens["refresh_token"])

# Teste rapido: o que esta a tocar agora?
req = urllib.request.Request(
    "https://api.spotify.com/v1/me/player/currently-playing",
    headers={"Authorization": f"Bearer {tokens['access_token']}"},
)
try:
    with urllib.request.urlopen(req) as resp:
        if resp.status == 204:
            print("\nTeste: nada a tocar neste momento (poe uma musica e volta a testar).")
        else:
            data = json.load(resp)
            item = data.get("item") or {}
            artistas = ", ".join(a["name"] for a in item.get("artists", []))
            print(f"\nTeste: a tocar agora -> {item.get('name')} - {artistas}")
except urllib.error.HTTPError as e:
    print(f"\nTeste falhou (erro {e.code}): {e.read().decode()}")
    print("O refresh token acima continua valido; manda-me este erro.")
