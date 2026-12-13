// Template for the secrets file.
//
// 1. Copy this file to "secrets.h" (in the same src/ folder).
// 2. Fill in the 4 values.
// 3. secrets.h is listed in .gitignore: it never goes to GitHub.

#pragma once

#define WIFI_SSID             "your-2.4GHz-network"   // the ESP32 only connects to 2.4 GHz networks
#define WIFI_PASS             "your-wifi-password"
#define SPOTIFY_CLIENT_ID     "your-app-client-id"    // developer.spotify.com/dashboard
#define SPOTIFY_REFRESH_TOKEN "refresh-token"         // obtained with tools/get_token.py
