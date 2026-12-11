// Modelo do ficheiro de segredos.
//
// 1. Copia este ficheiro para "secrets.h" (na mesma pasta src/).
// 2. Preenche os 4 valores.
// 3. O secrets.h esta no .gitignore: nunca vai para o GitHub.

#pragma once

#define WIFI_SSID             "nome-da-rede-2.4GHz"   // o ESP32 so liga a redes de 2,4 GHz
#define WIFI_PASS             "password-do-wifi"
#define SPOTIFY_CLIENT_ID     "client-id-da-tua-app"  // developer.spotify.com/dashboard
#define SPOTIFY_REFRESH_TOKEN "refresh-token"         // obtido com ferramentas/get_token.py
