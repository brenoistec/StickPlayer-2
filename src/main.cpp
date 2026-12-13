// StickPlayer - a mini Spotify display and remote for the M5Stack StickS3.
//
//  Blue button, single click -> play / pause
//  Blue button, double click -> previous track
//  Side button               -> next track
//
// How it works
// ------------
// The ESP32-S3 has 2 cores:
//  - Core 1 (the normal Arduino loop): draws the screen ~30x/s and reads the buttons.
//  - Core 0 (the "network" task): talks to Spotify (slow HTTPS requests).
// So network requests never freeze the marquee or the progress bar.
// Data shared between the two cores is protected by a mutex: only one core
// at a time may touch it.
//
// Other features
// --------------
//  - Album cover (downloaded from Spotify, only when the track changes)
//  - Scrolling track title (marquee) when it does not fit
//  - Drawing into an off-screen sprite -> no flicker
//  - Accents are stripped (e -> e) because the FreeSans fonts are ASCII only
//  - Battery indicator
//  - Verified HTTPS: the Stick only talks to servers whose certificate is signed
//    by a root listed in certificates.h. The clock is synced over NTP first,
//    because certificate validation needs the correct date.
//    If something fails, set VERIFY_HTTPS = false to go back to insecure mode.
//
// Battery saving
// --------------
//  - Music playing: normal screen, polls Spotify every 3 s.
//  - Paused / nothing playing for 30 s: screen dims, polls every 10 s.
//  - After 2 min without activity: screen off, polls every 15 s.
//  - Pressing a button while the screen is dim/off ONLY wakes the screen
//    (it does not send pause/next by mistake).
//  - If music starts playing on another device, the screen wakes up by itself.

#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include "secrets.h"
#include "certificates.h"
#include <time.h>

const bool VERIFY_HTTPS = true;

void prepareClient(WiFiClientSecure& c) {
  if (VERIFY_HTTPS) c.setCACert(ROOT_CAS);
  else c.setInsecure();
}

// ---------- synchronisation between cores ----------
SemaphoreHandle_t stateMutex;   // recursive mutex
#define LOCK_STATE()   xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY)
#define UNLOCK_STATE() xSemaphoreGiveRecursive(stateMutex)

enum Command { CMD_NONE = 0, CMD_PAUSE = 1, CMD_PLAY = 2, CMD_NEXT = 3, CMD_PREVIOUS = 4 };
volatile int pendingCommand = CMD_NONE;   // buttons -> network task

// Temporary notice (stays on screen for a few seconds, even if Spotify answers)
String notice = "";
unsigned long noticeUntil = 0;

unsigned long ignoreClicksUntil = 0;      // after waking the screen

// ---------- battery saving (adjust these values if you like) ----------
const uint8_t BRIGHTNESS_NORMAL = 150;           // 0..255
const uint8_t BRIGHTNESS_LOW = 20;
const unsigned long DIM_AFTER_MS = 30000;        // 30 s without activity
const unsigned long SLEEP_AFTER_MS = 120000;     // 2 min without activity

enum ScreenMode { SCREEN_NORMAL = 0, SCREEN_DIM = 1, SCREEN_OFF = 2 };
volatile int screenMode = SCREEN_NORMAL;
unsigned long lastActivity = 0;

// ---------- colours (set in setup) ----------
uint16_t COL_GREEN, COL_GREY_TEXT, COL_GREY_BAR, COL_BACKGROUND, COL_ORANGE;

// ---------- screen ----------
M5Canvas screen(&M5.Display);   // buffer for the whole screen (240x135)
M5Canvas cover(&M5.Display);    // album cover (64x64)
const int COVER_SIZE = 64;
bool hasCover = false;

// ---------- Spotify state ----------
Preferences prefs;
String refreshToken;
String accessToken;
unsigned long tokenExpiresAt = 0;

String trackId = "";
String track = "";
String artist = "";
bool isPlaying = false;
long progressMs = 0;
unsigned long progressTimestamp = 0;   // millis() when progressMs was received
long durationMs = 1;
String status = "Starting...";

const unsigned long POLL_INTERVAL_PLAYING_MS = 3000;

// ---------- marquee (scrolling text) ----------
int scrollOffset = 0;
unsigned long marqueePauseStart = 0;
unsigned long lastScrollStep = 0;
const int MARQUEE_GAP = 40;

// =====================================================================
// Accents: the FreeSans fonts only contain ASCII, so we convert UTF-8
// "Ele É" -> "Ele E", "Coração" -> "Coracao"
// =====================================================================
String stripAccents(const String& in) {
  // Table for U+00C0 ... U+00FF (UTF-8 bytes: 0xC3 0x80 ... 0xC3 0xBF)
  static const char table[] =
    "AAAAAA" "A" "C" "EEEE" "IIII" "D" "N" "OOOOO" "x" "O" "UUUU" "Y" "T" "s"
    "aaaaaa" "a" "c" "eeee" "iiii" "d" "n" "ooooo" "/" "o" "uuuu" "y" "t" "y";

  String out;
  out.reserve(in.length());
  const uint8_t* p = (const uint8_t*)in.c_str();
  size_t n = in.length();
  size_t i = 0;
  while (i < n) {
    uint8_t c = p[i];
    if (c < 0x80) {                                   // plain ASCII
      out += (char)c;
      i++;
    } else if (c == 0xC3 && i + 1 < n) {              // accented Latin letters
      out += table[p[i + 1] - 0x80];
      i += 2;
    } else if (c == 0xC2 && i + 1 < n && p[i + 1] == 0xA0) {  // non-breaking space
      out += ' ';
      i += 2;
    } else if (c == 0xE2 && i + 2 < n && p[i + 1] == 0x80) {  // typographic punctuation
      switch (p[i + 2]) {
        case 0x98: case 0x99: out += '\''; break;     // ‘ ’
        case 0x9C: case 0x9D: out += '"'; break;      // “ ”
        case 0x93: case 0x94: out += '-'; break;      // – —
        case 0xA6: out += "..."; break;               // …
        default: out += '?';
      }
      i += 3;
    } else {                                          // other alphabet: '?'
      int len = 1;
      if ((c & 0xE0) == 0xC0) len = 2;
      else if ((c & 0xF0) == 0xE0) len = 3;
      else if ((c & 0xF8) == 0xF0) len = 4;
      out += '?';
      i += len;
    }
  }
  return out;
}

// Cuts the text with "..." if it does not fit (uses the current font of 'screen')
String fitText(const String& text, int maxWidth) {
  if (screen.textWidth(text) <= maxWidth) return text;
  String t = text;
  while (t.length() > 0 && screen.textWidth(t + "...") > maxWidth) t.remove(t.length() - 1);
  return t + "...";
}

String formatTime(long ms) {
  char b[12];
  snprintf(b, sizeof(b), "%ld:%02ld", ms / 60000, (ms / 1000) % 60);
  return String(b);
}

long currentProgress() {
  long p = progressMs;
  if (isPlaying) p += millis() - progressTimestamp;
  if (p > durationMs) p = durationMs;
  return p;
}

// =====================================================================
// Drawing
// =====================================================================
void drawBattery(int rightX, int y) {
  int level = M5.Power.getBatteryLevel();
  if (level < 0) return;
  // 18x9 body + small "tip"
  int x = rightX - 21;
  screen.drawRoundRect(x, y, 18, 9, 2, COL_GREY_TEXT);
  screen.fillRect(x + 18, y + 3, 2, 3, COL_GREY_TEXT);
  int filled = (14 * level) / 100;
  screen.fillRect(x + 2, y + 2, filled, 5, level <= 20 ? TFT_RED : COL_GREY_TEXT);
}

void drawIdleScreen() {
  // Icon: green circle with a musical note
  int cx = 120, cy = 45;
  screen.fillCircle(cx, cy, 24, COL_GREEN);
  screen.fillCircle(cx - 8, cy + 9, 5, COL_BACKGROUND);        // note head 1
  screen.fillCircle(cx + 8, cy + 6, 5, COL_BACKGROUND);        // note head 2
  screen.fillRect(cx - 4, cy - 12, 3, 21, COL_BACKGROUND);     // stem 1
  screen.fillRect(cx + 12, cy - 15, 3, 21, COL_BACKGROUND);    // stem 2
  screen.fillTriangle(cx - 4, cy - 12, cx + 15, cy - 15, cx + 15, cy - 9, COL_BACKGROUND);  // beam
  screen.fillTriangle(cx - 4, cy - 12, cx - 4, cy - 6, cx + 15, cy - 9, COL_BACKGROUND);
  screen.setFont(&fonts::FreeSansBold9pt7b);
  screen.setTextColor(TFT_WHITE);
  screen.setTextDatum(top_center);
  screen.drawString("StickPlayer", 120, 80);

  screen.setFont(&fonts::Font2);
  screen.setTextColor(COL_GREY_TEXT);
  screen.drawString(fitText(status, 230), 120, 104);
  screen.setTextDatum(top_left);
}

void drawTrackScreen() {
  const int textX = 8 + COVER_SIZE + 10;        // 82
  const int textMaxWidth = 240 - textX - 8;     // 150

  // --- cover ---
  if (hasCover) {
    cover.pushSprite(&screen, 8, 10);
  } else {
    screen.fillRoundRect(8, 10, COVER_SIZE, COVER_SIZE, 6, COL_GREY_BAR);
    screen.fillCircle(8 + COVER_SIZE / 2, 10 + COVER_SIZE / 2, 14, COL_GREY_TEXT);
    screen.fillCircle(8 + COVER_SIZE / 2, 10 + COVER_SIZE / 2, 4, COL_GREY_BAR);
  }

  // --- state (PLAYING / PAUSED) ---
  screen.setFont(&fonts::Font0);
  screen.setTextDatum(top_left);
  if (isPlaying) {
    screen.setTextColor(COL_GREEN);
    // 3 little equaliser bars
    for (int k = 0; k < 3; k++) {
      int h = 3 + ((millis() / 150 + k * 2) % 6);
      screen.fillRect(textX + k * 4, 18 - h, 3, h, COL_GREEN);
    }
    screen.drawString("PLAYING", textX + 16, 11);
  } else {
    screen.setTextColor(COL_ORANGE);
    screen.fillRect(textX, 10, 3, 9, COL_ORANGE);
    screen.fillRect(textX + 5, 10, 3, 9, COL_ORANGE);
    screen.drawString("PAUSED", textX + 16, 11);
  }
  drawBattery(232, 10);

  // --- track name (scrolls if it is long) ---
  screen.setFont(&fonts::FreeSansBold12pt7b);
  screen.setTextColor(TFT_WHITE);
  int trackWidth = screen.textWidth(track);
  const int trackY = 30;
  if (trackWidth <= textMaxWidth) {
    screen.drawString(track, textX, trackY);
  } else {
    screen.setClipRect(textX, trackY - 2, textMaxWidth, 30);
    screen.drawString(track, textX - scrollOffset, trackY);
    screen.drawString(track, textX - scrollOffset + trackWidth + MARQUEE_GAP, trackY);
    screen.clearClipRect();
  }

  // --- artist ---
  screen.setFont(&fonts::FreeSans9pt7b);
  screen.setTextColor(COL_GREY_TEXT);
  screen.drawString(fitText(artist, textMaxWidth), textX, 58);

  // --- progress bar ---
  long progress = currentProgress();
  const int barX = 8, barY = 92, barWidth = 224;
  int filled = (int)((float)progress / (float)durationMs * barWidth);
  if (filled > barWidth) filled = barWidth;
  screen.fillRoundRect(barX, barY, barWidth, 4, 2, COL_GREY_BAR);
  if (filled > 0) screen.fillRoundRect(barX, barY, filled, 4, 2, isPlaying ? COL_GREEN : TFT_WHITE);
  screen.fillCircle(barX + filled, barY + 2, 5, TFT_WHITE);

  // --- times ---
  screen.setFont(&fonts::Font2);
  screen.setTextColor(COL_GREY_TEXT);
  screen.setTextDatum(top_left);
  screen.drawString(formatTime(progress), barX, 102);
  screen.setTextDatum(top_right);
  screen.drawString(formatTime(durationMs), barX + barWidth, 102);
  screen.setTextDatum(top_left);

  // --- message line: a temporary notice has priority over the status ---
  String line = (millis() < noticeUntil) ? notice : status;
  if (line.length() > 0) {
    screen.setFont(&fonts::Font0);
    screen.setTextColor(TFT_YELLOW);
    screen.setTextDatum(top_center);
    screen.drawString(fitText(line, 230), 120, 124);
    screen.setTextDatum(top_left);
  }
}

void draw() {
  LOCK_STATE();
  screen.fillSprite(COL_BACKGROUND);
  if (track.length() == 0) drawIdleScreen();
  else drawTrackScreen();
  screen.pushSprite(0, 0);
  UNLOCK_STATE();
}

void setStatus(const String& s) {
  LOCK_STATE();
  status = s;
  UNLOCK_STATE();
}

void showNotice(const String& text, unsigned long duration = 4000) {
  LOCK_STATE();
  notice = text;
  noticeUntil = millis() + duration;
  UNLOCK_STATE();
  Serial.println("NOTICE: " + text);
}

// Advances the marquee: pauses 2 s at the start, then slides 1 px every 30 ms
void advanceMarquee() {
  screen.setFont(&fonts::FreeSansBold12pt7b);
  int width = screen.textWidth(track);
  if (width <= 150) { scrollOffset = 0; return; }
  if (scrollOffset == 0 && millis() - marqueePauseStart < 2000) return;
  if (millis() - lastScrollStep < 30) return;
  lastScrollStep = millis();
  scrollOffset++;
  if (scrollOffset >= width + MARQUEE_GAP) {
    scrollOffset = 0;
    marqueePauseStart = millis();
  }
}

// =====================================================================
// Tokens
// =====================================================================
bool refreshAccessToken() {
  WiFiClientSecure client;
  prepareClient(client);
  HTTPClient http;
  http.begin(client, "https://accounts.spotify.com/api/token");
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  String body = "grant_type=refresh_token&refresh_token=" + refreshToken +
                "&client_id=" + String(SPOTIFY_CLIENT_ID);
  int code = http.POST(body);
  String response = http.getString();
  if (code < 0) {
    char tlsError[100] = "";
    client.lastError(tlsError, sizeof(tlsError));
    Serial.printf("Token: connection failed: %s | TLS: %s\n", http.errorToString(code).c_str(), tlsError);
  }
  http.end();

  if (code != 200) {
    Serial.printf("Error refreshing token (%d): %s\n", code, response.c_str());
    if (code < 0) setStatus("Secure connection failed (see Serial)");
    else setStatus("Token error " + String(code) + " - rerun get_token.py");
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, response)) { setStatus("Invalid token response"); return false; }

  accessToken = doc["access_token"].as<String>();
  long expiresInSec = doc["expires_in"] | 3600;
  tokenExpiresAt = millis() + (expiresInSec - 60) * 1000UL;

  // Spotify may rotate the refresh token: if so, keep the new one in flash (NVS)
  if (doc["refresh_token"].is<const char*>()) {
    String newToken = doc["refresh_token"].as<String>();
    if (newToken.length() > 0 && newToken != refreshToken) {
      refreshToken = newToken;
      prefs.putString("refresh", refreshToken);
      Serial.println("New refresh token saved to NVS.");
    }
  }
  Serial.println("Access token refreshed.");
  return true;
}

bool ensureToken() {
  if (accessToken.length() == 0 || millis() > tokenExpiresAt) return refreshAccessToken();
  return true;
}

// =====================================================================
// API
// =====================================================================
int apiRequest(const char* method, const String& path, String& response) {
  if (!ensureToken()) return -1;
  WiFiClientSecure client;
  prepareClient(client);
  HTTPClient http;
  http.begin(client, "https://api.spotify.com/v1" + path);
  http.addHeader("Authorization", "Bearer " + accessToken);
  int code;
  if (strcmp(method, "GET") == 0) {
    code = http.GET();
  } else {
    http.addHeader("Content-Length", "0");
    code = http.sendRequest(method, "");
  }
  response = (code > 0) ? http.getString() : "";
  if (code < 0) {
    char tlsError[100] = "";
    client.lastError(tlsError, sizeof(tlsError));
    Serial.printf("Connection failed: %s | TLS: %s\n", http.errorToString(code).c_str(), tlsError);
  }
  http.end();
  if (code == 401) accessToken = "";   // token rejected: renew it on the next request
  return code;
}

// Downloads the cover (small JPEG) and draws it into the 'cover' sprite
bool downloadCover(const String& url, int imageWidth) {
  WiFiClientSecure client;
  prepareClient(client);
  HTTPClient http;
  http.begin(client, url);
  int code = http.GET();
  if (code != 200) { http.end(); return false; }

  int size = http.getSize();
  if (size <= 0 || size > 200000) { http.end(); return false; }

  uint8_t* buf = (uint8_t*)ps_malloc(size);
  if (!buf) buf = (uint8_t*)malloc(size);
  if (!buf) { http.end(); return false; }

  WiFiClient* stream = http.getStreamPtr();
  int bytesRead = 0;
  unsigned long start = millis();
  while (bytesRead < size && millis() - start < 6000) {
    size_t avail = stream->available();
    if (avail) {
      size_t want = (size_t)(size - bytesRead);
      if (avail < want) want = avail;
      bytesRead += stream->readBytes(buf + bytesRead, want);
    } else if (!http.connected()) {
      break;
    } else {
      delay(2);
    }
  }
  http.end();

  bool ok = false;
  if (bytesRead == size) {
    float scale = (float)COVER_SIZE / (float)(imageWidth > 0 ? imageWidth : COVER_SIZE);
    LOCK_STATE();   // the display core must not use the cover while we draw it
    cover.fillSprite(COL_GREY_BAR);
    ok = cover.drawJpg(buf, size, 0, 0, COVER_SIZE, COVER_SIZE, 0, 0, scale, scale);
    hasCover = ok;
    UNLOCK_STATE();
  }
  free(buf);
  Serial.printf("Cover: %s (%d bytes)\n", ok ? "ok" : "failed", size);
  return ok;
}

void updateTrack() {
  String response;
  int code = apiRequest("GET", "/me/player/currently-playing", response);

  if (code == 204) {
    LOCK_STATE(); track = ""; trackId = ""; status = "Nothing playing on Spotify"; UNLOCK_STATE();
    return;
  }
  if (code != 200) {
    if (code > 0) Serial.printf("currently-playing -> %d: %s\n", code, response.c_str());
    if (code != 401) setStatus("API error " + String(code));
    return;
  }

  // The full response is huge: keep only the fields we need
  JsonDocument filter;
  filter["is_playing"] = true;
  filter["progress_ms"] = true;
  filter["item"]["id"] = true;
  filter["item"]["name"] = true;
  filter["item"]["duration_ms"] = true;
  filter["item"]["artists"][0]["name"] = true;
  filter["item"]["album"]["images"][0]["url"] = true;
  filter["item"]["album"]["images"][0]["width"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, response, DeserializationOption::Filter(filter))) {
    setStatus("Invalid JSON");
    return;
  }
  if (doc["item"].isNull()) {
    LOCK_STATE(); track = ""; trackId = ""; status = "Playing something without details"; UNLOCK_STATE();
    return;
  }

  // 1) Read everything into local variables (no mutex: this can take a while)
  String newId = doc["item"]["id"].as<String>();
  String newTrack = stripAccents(doc["item"]["name"].as<String>());
  String artists = "";
  for (JsonVariant x : doc["item"]["artists"].as<JsonArray>()) {
    if (artists.length() > 0) artists += ", ";
    artists += x["name"].as<String>();
  }
  String newArtist = stripAccents(artists);
  bool newIsPlaying = doc["is_playing"] | false;
  long newProgress = doc["progress_ms"] | 0;
  long newDuration = doc["item"]["duration_ms"] | 1;
  if (newDuration <= 0) newDuration = 1;

  // Pick the smallest cover image (64x64 is all we need)
  String url = "";
  int width = 0;
  for (JsonVariant img : doc["item"]["album"]["images"].as<JsonArray>()) {
    int w = img["width"] | 0;
    if (url.length() == 0 || (w > 0 && w < width)) {
      url = img["url"].as<String>();
      width = w;
    }
  }

  // 2) Copy to the shared state (with the mutex, very fast)
  bool trackChanged;
  LOCK_STATE();
  trackChanged = (newId != trackId);
  track = newTrack;
  artist = newArtist;
  isPlaying = newIsPlaying;
  progressMs = newProgress;
  progressTimestamp = millis();
  durationMs = newDuration;
  status = "";
  if (trackChanged) {
    trackId = newId;
    scrollOffset = 0;
    marqueePauseStart = millis();
    hasCover = false;
  }
  UNLOCK_STATE();

  // 3) New track -> download the cover (no mutex; only the decoding uses it)
  if (trackChanged && url.length() > 0) downloadCover(url, width);
}

void handleControlError(int code) {
  if (code == 403) showNotice("Spotify refused the command (403)");
  else if (code == 404) showNotice("Open Spotify on a device");
  else if (code >= 300 || code < 0) showNotice("Control error " + String(code));
}

void executeCommand(int cmd) {
  String response;
  int code;
  if (cmd == CMD_PAUSE)         code = apiRequest("PUT", "/me/player/pause", response);
  else if (cmd == CMD_PLAY)     code = apiRequest("PUT", "/me/player/play", response);
  else if (cmd == CMD_PREVIOUS) code = apiRequest("POST", "/me/player/previous", response);
  else                          code = apiRequest("POST", "/me/player/next", response);
  if (!(code >= 200 && code < 300)) handleControlError(code);
}

// Fewer requests when nobody is looking/listening = less Wi-Fi = more battery
unsigned long currentPollInterval() {
  if (screenMode == SCREEN_OFF) return 15000;
  LOCK_STATE();
  bool playing = isPlaying;
  UNLOCK_STATE();
  return playing ? POLL_INTERVAL_PLAYING_MS : 10000;
}

// ---------------------------------------------------------------------
// Network task (runs on core 0)
// ---------------------------------------------------------------------
void networkTask(void*) {
  unsigned long lastRequest = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      setStatus("Wi-Fi down, reconnecting...");
      WiFi.reconnect();
      vTaskDelay(pdMS_TO_TICKS(3000));
      continue;
    }

    int cmd = pendingCommand;
    if (cmd != CMD_NONE) {
      pendingCommand = CMD_NONE;
      executeCommand(cmd);
      vTaskDelay(pdMS_TO_TICKS((cmd == CMD_NEXT || cmd == CMD_PREVIOUS) ? 600 : 400));  // give Spotify time to apply it
      updateTrack();
      lastRequest = millis();
    } else if (millis() - lastRequest > currentPollInterval()) {
      updateTrack();
      lastRequest = millis();
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

// =====================================================================
// Wi-Fi
// =====================================================================
void connectWifi() {
  status = "Connecting to Wi-Fi...";
  track = "";
  draw();
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(250);
    if (millis() - start > 20000) {
      status = "Wi-Fi failed: 2.4 GHz network? password?";
      draw();
      WiFi.disconnect();
      delay(2000);
      WiFi.begin(WIFI_SSID, WIFI_PASS);
      start = millis();
    }
  }
  Serial.print("Wi-Fi connected. IP: ");
  Serial.println(WiFi.localIP());
  status = "Wi-Fi connected";
  draw();
}

// =====================================================================
// Startup and main loop
// =====================================================================
void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);
  M5.Display.setRotation(1);
  M5.Display.setBrightness(BRIGHTNESS_NORMAL);
  Serial.begin(115200);

  stateMutex = xSemaphoreCreateRecursiveMutex();

  COL_GREEN      = M5.Display.color565(30, 215, 96);    // Spotify green
  COL_GREY_TEXT  = M5.Display.color565(179, 179, 179);
  COL_GREY_BAR   = M5.Display.color565(64, 64, 64);
  COL_BACKGROUND = M5.Display.color565(18, 18, 18);     // Spotify black
  COL_ORANGE     = M5.Display.color565(255, 165, 0);

  screen.setColorDepth(16);
  screen.createSprite(M5.Display.width(), M5.Display.height());
  cover.setColorDepth(16);
  cover.createSprite(COVER_SIZE, COVER_SIZE);

  // The refresh token lives in flash (NVS) because Spotify may rotate it.
  // The "inicial" key remembers which token secrets.h had last time: if you put
  // a new token in secrets.h, it replaces the one stored in flash.
  prefs.begin("spotify", false);
  if (prefs.getString("inicial", "") != SPOTIFY_REFRESH_TOKEN) {
    prefs.putString("inicial", SPOTIFY_REFRESH_TOKEN);
    prefs.putString("refresh", SPOTIFY_REFRESH_TOKEN);
  }
  refreshToken = prefs.getString("refresh", SPOTIFY_REFRESH_TOKEN);

  connectWifi();

  // Sync the clock (needs Wi-Fi). Waits up to 10 s.
  setStatus("Syncing clock...");
  draw();
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  unsigned long t0 = millis();
  while (time(nullptr) < 1700000000 && millis() - t0 < 10000) delay(200);
  Serial.printf("Clock: %ld\n", (long)time(nullptr));

  setStatus("Talking to Spotify...");
  draw();

  // Start the network task on core 0 (24 KB of stack: HTTPS needs room)
  lastActivity = millis();
  xTaskCreatePinnedToCore(networkTask, "network", 24576, nullptr, 1, nullptr, 0);
}

unsigned long lastDraw = 0;

void setScreenMode(int mode) {
  if (mode == screenMode) return;
  if (mode == SCREEN_OFF) {
    M5.Display.setBrightness(0);
    M5.Display.sleep();                 // turn off the display controller
  } else {
    if (screenMode == SCREEN_OFF) M5.Display.wakeup();
    M5.Display.setBrightness(mode == SCREEN_NORMAL ? BRIGHTNESS_NORMAL : BRIGHTNESS_LOW);
  }
  screenMode = mode;
  Serial.printf("Screen mode: %d\n", mode);
}

void loop() {
  M5.update();

  // With the screen dim/off, the 1st press only wakes it (and ignores that press's clicks)
  if ((M5.BtnA.wasPressed() || M5.BtnB.wasPressed()) && screenMode != SCREEN_NORMAL) {
    lastActivity = millis();
    setScreenMode(SCREEN_NORMAL);
    ignoreClicksUntil = millis() + 700;
  }
  bool ignore = millis() < ignoreClicksUntil;

  // --- Blue button ---
  if (!ignore && M5.BtnA.wasSingleClicked()) {          // 1 click: play/pause
    Serial.println("BtnA: 1 click");
    lastActivity = millis();
    LOCK_STATE();
    if (track.length() > 0) {
      // Optimistic update: change the screen right away, Spotify confirms later
      progressMs = currentProgress();
      progressTimestamp = millis();
      pendingCommand = isPlaying ? CMD_PAUSE : CMD_PLAY;
      isPlaying = !isPlaying;
    } else {
      pendingCommand = CMD_PLAY;
    }
    UNLOCK_STATE();
  }
  if (!ignore && M5.BtnA.wasDoubleClicked()) {          // 2 clicks: previous
    Serial.println("BtnA: 2 clicks");
    lastActivity = millis();
    setStatus("Going back...");
    pendingCommand = CMD_PREVIOUS;
  }
  // --- Side button: next ---
  if (!ignore && M5.BtnB.wasClicked()) {
    Serial.println("BtnB: next");
    lastActivity = millis();
    setStatus("Skipping to next...");
    pendingCommand = CMD_NEXT;
  }

  // Music playing counts as activity (wakes the screen by itself)
  LOCK_STATE();
  bool playing = isPlaying && track.length() > 0;
  UNLOCK_STATE();
  if (playing) lastActivity = millis();

  unsigned long idleMs = millis() - lastActivity;
  if (idleMs > SLEEP_AFTER_MS) setScreenMode(SCREEN_OFF);
  else if (idleMs > DIM_AFTER_MS) setScreenMode(SCREEN_DIM);
  else setScreenMode(SCREEN_NORMAL);

  // Draw: 30x/s normal, 5x/s dim, nothing when off
  unsigned long period = (screenMode == SCREEN_NORMAL) ? 33 : 200;
  if (screenMode != SCREEN_OFF && millis() - lastDraw > period) {
    lastDraw = millis();
    LOCK_STATE();
    if (track.length() > 0) advanceMarquee();
    UNLOCK_STATE();
    draw();
  }

  delay(screenMode == SCREEN_OFF ? 50 : 5);
}
