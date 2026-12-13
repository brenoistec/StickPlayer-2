"""
Get the Spotify refresh token for StickPlayer (M5Stack StickS3).
Uses PKCE, so it does NOT need a Client Secret.

How to use (on your computer, NOT on the Stick), from the project folder:
    python3 tools/get_token.py

The script:
  1. asks only for the Client ID;
  2. opens the browser on Spotify's authorisation page;
  3. receives the code at http://127.0.0.1:8888/callback;
  4. exchanges the code for tokens and prints the REFRESH TOKEN.

Only uses the Python standard library (no pip install needed).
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

REDIRECT_URI = "http://127.0.0.1:8888/callback"  # must match the one registered in the Dashboard
SCOPES = " ".join([
    "user-read-currently-playing",   # see the track that is playing
    "user-read-playback-state",      # see playback state (paused, device)
    "user-modify-playback-state",    # play/pause/next (needs Premium)
])

client_id = input("Client ID: ").strip()

# PKCE: instead of a secret, we create a one-time secret (the verifier)
# and send Spotify only its hash (the challenge).
code_verifier = secrets.token_urlsafe(64)
code_challenge = base64.urlsafe_b64encode(
    hashlib.sha256(code_verifier.encode()).digest()
).decode().rstrip("=")

state = secrets.token_urlsafe(16)  # protects against forged responses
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
        self.wfile.write("<h2>Done! You can close this window and go back to the terminal.</h2>".encode())

    def log_message(self, *args):
        pass  # keep the terminal clean


print("\nOpening the browser so you can authorise the app...")
print("If it does not open by itself, copy this link into your browser:\n" + auth_url + "\n")
webbrowser.open(auth_url)

server = http.server.HTTPServer(("127.0.0.1", 8888), CallbackHandler)
server.handle_request()  # waits for a single request (the callback)
server.server_close()

if result.get("error"):
    raise SystemExit(f"Authorisation refused: {result['error']}")
if result.get("state") != state:
    raise SystemExit("The 'state' does not match. Try again.")

# Exchange the code for tokens (with the verifier instead of a secret)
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
    raise SystemExit(f"Error {e.code}: {e.read().decode()}")

print("\n=== SUCCESS ===")
print("Granted scopes:", tokens.get("scope"))
print("\nREFRESH TOKEN (keep it safe, it is as private as a password):\n")
print(tokens["refresh_token"])

# Quick test: what is playing right now?
req = urllib.request.Request(
    "https://api.spotify.com/v1/me/player/currently-playing",
    headers={"Authorization": f"Bearer {tokens['access_token']}"},
)
try:
    with urllib.request.urlopen(req) as resp:
        if resp.status == 204:
            print("\nTest: nothing playing right now (play a song and test again).")
        else:
            data = json.load(resp)
            item = data.get("item") or {}
            artists = ", ".join(a["name"] for a in item.get("artists", []))
            print(f"\nTest: now playing -> {item.get('name')} - {artists}")
except urllib.error.HTTPError as e:
    print(f"\nTest failed (error {e.code}): {e.read().decode()}")
    print("The refresh token above is still valid; the test only failed.")
