# StickPlayer 🎵

A mini Spotify display and remote, built on an **M5Stack StickS3** (ESP32-S3).

It shows the song playing on your Spotify account, on any device (computer, phone, speaker), and lets you control it with the Stick's buttons.

<p align="center">
  <img src="images/stickplayer.jpg" alt="StickPlayer on its start screen" width="48%">
  <img src="images/stickplayer-side.jpg" alt="Side of the StickS3 with the side button" width="48%">
</p>

## Features

- **Now playing:** album cover, title (scrolls if it is long), artist, progress bar and times.
- **Button controls:**
  | Button | Action |
  |---|---|
  | Blue (front), 1 click | Play / pause |
  | Blue (front), 2 clicks | Previous track |
  | Side | Next track |
- **Smooth animation:** the screen and the network run on different cores of the ESP32-S3, so Spotify requests never freeze the animation.
- **Battery saving:** the screen dims after 30 s without activity and turns off after 2 min. It also polls Spotify less often when paused or with the screen off. The first press with the screen off only wakes it up.
- **Verified HTTPS:** the Stick only talks to servers with a valid Spotify certificate.
- **Login without a Client Secret:** uses OAuth with PKCE; the Stick renews its access on its own.

## What you need

- An M5Stack **StickS3**
- A **Spotify Premium** account (the API only allows playback control on Premium)
- A **2.4 GHz** Wi-Fi network (the ESP32 does not support 5 GHz)
- [VS Code](https://code.visualstudio.com/) with the [PlatformIO](https://platformio.org/) extension
- Python 3

## Setup

### 1. Create the Spotify app

1. Go to [developer.spotify.com/dashboard](https://developer.spotify.com/dashboard) and click **Create app**.
2. Under **Redirect URIs**, add `http://127.0.0.1:8888/callback` and click **Add**.
3. Under **APIs used**, choose **Web API**.
4. Copy the **Client ID**.

### 2. Get the refresh token

From the project folder, run:

```bash
python3 tools/get_token.py
```

The script asks for the Client ID, opens the browser so you can authorise the app, and prints the **refresh token** in the terminal.

> On macOS, if you get a `CERTIFICATE_VERIFY_FAILED` error, first run `Install Certificates.command`, found in the Python folder inside Applications.

### 3. Fill in the secrets

Copy `src/secrets_example.h` to `src/secrets.h` and fill in your Wi-Fi name and password, the Client ID and the refresh token.

`secrets.h` is in `.gitignore` and is never published.

### 4. Upload to the Stick

1. Open the project folder in VS Code.
2. Connect the Stick over USB and put it in **download mode**: hold the power button until the green LED blinks.
3. Click **Upload** (→) in the PlatformIO toolbar.
4. When it finishes, press the power button once to restart.

## Troubleshooting

| On screen | Fix |
|---|---|
| `Wi-Fi failed` | Check that the network is 2.4 GHz and the password is right. |
| `Token error 400` | The refresh token expired or was revoked. Run `get_token.py` again and re-upload. |
| `Secure connection failed` | The certificates changed. Regenerate them (see below) and re-upload. |
| `Open Spotify on a device` | There is no active Spotify player to control. |

### Regenerate the certificates

```bash
cd src
python3 ../tools/generate_certificates.py
```

It connects to Spotify's servers, finds the root certificates they use and rewrites `src/certificates.h`.

## Project structure

```
StickPlayer/
├── platformio.ini              board and library configuration
├── src/
│   ├── main.cpp                the Stick's program
│   ├── certificates.h          Spotify root certificates (HTTPS)
│   └── secrets_example.h       template for secrets.h
├── tools/
│   ├── get_token.py            Spotify login (PKCE) -> refresh token
│   └── generate_certificates.py  generates certificates.h
└── images/                     photos used in this README
```

## Libraries

- [M5Unified](https://github.com/m5stack/M5Unified): screen, buttons and battery
- [M5PM1](https://github.com/m5stack/M5PM1): StickS3 power management
- [ArduinoJson](https://arduinojson.org/): parsing the API responses

This project is not affiliated with Spotify.
