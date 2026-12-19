// wifi_tts.h — WiFi mode for the ESP32 Typing Trainer (v3)
// -----------------------------------------------------------
// What WiFi unlocks (vs offline Talkie):
//   1. Natural voice for ANY sentence — Google Translate TTS,
//      no API key, instead of Talkie's 360-word TI-99 vocab.
//   2. A true Sentence of the Day — NTP date + ZenQuotes /today
//      (free, no key), a fresh quote every calendar day.
//   3. No Talkie DAC patch needed for the *download* — the MP3
//      is cached first, then played offline.
//
// What WiFi does NOT do:
//   - It does NOT run at the same time as the K810. WiFi and
//     Classic Bluetooth share one 2.4 GHz radio, time-sliced.
//     Heavy simultaneous use drops both. So this file does WiFi
//     FIRST (fetch + cache MP3s), then WiFi OFF, then Bluetooth ON.
//     Typing itself is always offline after boot.
//   - It does NOT use ESP32-audioI2S. That library needs PSRAM
//     (min 2 MB) + an external I2S DAC — the CYD has no PSRAM and
//     its amp is the analog DAC on GPIO26. This file uses
//     ESP8266Audio + AudioOutputInternalDAC instead, which fits.
//
// Verified live 2026-11-23 (not on ESP32 hardware yet):
//   - GET https://zenquotes.io/api/today -> 200, {"q":"Have a vision.
//     Be demanding.","a":"Colin Powell",...}
//   - GET Google Translate TTS for "hello please type the word"
//     -> 200, 16,896 byte MP3, MPEG layer III, 24 kHz, mono.
//   Google TTS is unofficial and can break / rate-limit — if it
//   does, the code falls back to the offline Talkie sentence.
//
// DAC pin trap (same as Talkie, read this):
//   AudioOutputInternalDAC in mono mode drives DAC CH0 = GPIO25
//   only. The CYD amp is on GPIO26 = DAC CH1. The code below tries
//   SetChannels(2) so both DACs get audio; if you still hear
//   nothing, patch ESP8266Audio/src/AudioOutputInternalDAC.h:
//   change DAC_CHANNEL_MASK_CH0 -> DAC_CHANNEL_MASK_CH1 in
//   dac_init(), rebuild. That is the reliable fix.
//
// Files cached in LittleFS: /sotd.mp3, /good.mp3, /try.mp3
// (each ~15-30 KB; LittleFS partition is used, see platformio.ini)

#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include "AudioFileSourceLittleFS.h"
#include "AudioGeneratorMP3.h"
#include "AudioOutputInternalDAC.h"

// Curated plain sentences for typing practice (added 2026-12-02,
// after Jeff's hardware test found ZenQuotes quotes "somewhat
// nonsensical"). Each is one complete, concrete sentence, 40-85
// chars, common words only, no metaphor or abstraction. Rotated by
// calendar day (NTP yday % CURATED_COUNT); without WiFi/NTP the
// boot-rotation index in main.cpp picks the same list.
static const char *CURATED_SENTENCES[] = {
  "The cat sleeps on the warm rug by the window all afternoon.",
  "She walks to the shop to buy fresh bread and milk for lunch.",
  "The bus stops at the corner near the park every morning.",
  "He plants seeds in the garden and waters them after lunch.",
  "The dog runs across the field and chases the ball back to us.",
  "We read a short book together before bed every night.",
  "The rain falls on the roof while we cook soup in the kitchen.",
  "She ties her shoes and runs out the door to meet her friends.",
  "The train leaves the station just after nine in the morning.",
  "He writes a letter to his friend and puts it in the post box.",
  "The children build a tall tower from wooden blocks on the floor.",
  "We wash the dishes and dry them with a clean cloth after dinner.",
  "The sun rises over the hills and warms the cold morning air.",
  "She opens the window and lets the fresh air into the room.",
  "The farmer feeds the hens and collects eggs from the barn.",
  "He fixes the flat tire on his bike with a small pump and patch.",
  "We walk along the river path and watch the ducks swim past us.",
  "The baker mixes flour and water to make soft white bread.",
  "She sings a song while she sweeps the floor of the kitchen.",
  "The old clock ticks on the wall above the wooden desk.",
  "He carries a box of books up the stairs to the top floor.",
  "We pick apples from the tree and put them in a big basket.",
  "The baby laughs when her brother makes a funny face at her.",
  "She paints a picture of a house with a red door and a garden.",
  "The wind blows the leaves across the yard on a cold day.",
  "He reads the map and finds the short road to the lake.",
  "We drink hot tea and talk about the plans for the weekend.",
  "The nurse checks the boy and gives him a small bandage for his knee.",
  "She folds the clean clothes and puts them in the drawer.",
  "The fish swims under the bridge and hides among the green plants.",
};
static const int CURATED_COUNT = sizeof(CURATED_SENTENCES) / sizeof(CURATED_SENTENCES[0]);

static String wifiUrlEncode(const String &s) {
  String out;
  const char *hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out += c;
    else if (c == ' ') out += "%20";
    else { out += '%'; out += hex[(c >> 4) & 0xF]; out += hex[c & 0xF]; }
  }
  return out;
}

// Keep only characters the trainer can type / display, max 90 chars.
static String wifiSanitizeSentence(String q) {
  String out;
  for (size_t i = 0; i < q.length() && out.length() < 90; i++) {
    char c = q[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == ' ' || c == '.' || c == ',' ||
        c == '\'' || c == '-' || c == '?' || c == '!' || c == ';' || c == ':') out += c;
  }
  out.trim();
  // Cut at the last space so we don't end mid-word.
  if (out.length() >= 90) {
    int sp = out.lastIndexOf(' ');
    if (sp > 20) out = out.substring(0, sp);
  }
  return out;
}

// ZenQuotes filter (used only when USE_CURATED_SENTENCES is 0):
// accept only one complete, plain sentence — 40-90 chars, exactly
// one full stop at the end, no colon, semicolon, quote or bracket,
// no second sentence hiding after the first stop. Abstract quotes
// like "Absurdity is the ecstasy of intellectualism." fail on
// length (< 40) or on being a fragment, and fall back to curated.
static bool wifiIsPlainSentence(const String &s) {
  if (s.length() < 40 || s.length() > 90) return false;
  if (!s.endsWith(".")) return false;
  int stops = 0;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '.') stops++;
    if (c == ':' || c == ';' || c == '"' || c == '(' || c == ')') return false;
  }
  return stops == 1;
}

// Audio helpers only exist when a speaker is fitted (USE_SPEAKER 1);
// with USE_SPEAKER 0 they would be unused static functions.
#if USE_SPEAKER
static bool wifiDownloadTts(const String &text, const char *path) {
  if (text.length() == 0 || text.length() > 180) return false;
  WiFiClientSecure client;
  client.setInsecure();  // hobby project; no cert validation for Google TTS
  HTTPClient http;
  String url = "https://translate.google.com/translate_tts?ie=UTF-8&tl=en&client=tw-ob&q=" + wifiUrlEncode(text);
  http.begin(client, url);
  http.addHeader("User-Agent", "Mozilla/5.0");
  int code = http.GET();
  Serial.printf("TTS '%s' -> HTTP %d\n", path, code);
  if (code != 200) { http.end(); return false; }
  File f = LittleFS.open(path, "w");
  if (!f) { http.end(); return false; }
  WiFiClient *stream = http.getStreamPtr();
  uint8_t buf[512];
  size_t total = 0;
  while (http.connected() && (stream->available() || total == 0)) {
    int n = stream->readBytes(buf, sizeof(buf));
    if (n <= 0) break;
    f.write(buf, n);
    total += n;
    if (total > 200000) break;  // sanity cap
  }
  f.close();
  http.end();
  Serial.printf("  saved %u bytes to %s\n", (unsigned)total, path);
  return total > 1000;
}

static void wifiPlayMp3(const char *path) {
  if (!LittleFS.exists(path)) { Serial.printf("No audio file %s\n", path); return; }
  AudioFileSourceLittleFS *file = new AudioFileSourceLittleFS(path);
  AudioOutputInternalDAC *out = new AudioOutputInternalDAC();
  AudioGeneratorMP3 *mp3 = new AudioGeneratorMP3();
  // Try stereo so GPIO26 (DAC CH1, the CYD amp) gets audio too.
  // If silent, patch AudioOutputInternalDAC.h CH0 -> CH1 (see header).
  out->SetChannels(2);
  if (mp3->begin(file, out)) {
    while (mp3->isRunning()) {
      if (!mp3->loop()) mp3->stop();
      delay(1);
    }
  } else {
    Serial.printf("MP3 begin failed: %s\n", path);
  }
  delete mp3; delete out; delete file;
}
#endif  // USE_SPEAKER

// Call ONCE at boot, BEFORE Classic Bluetooth starts.
// Returns true + fills outSentence if a fresh WiFi sentence was cached.
static bool wifiCacheSentenceOfDay(const char *ssid, const char *pass,
                                   long gmtOffset, int daylightOffset,
                                   String &outSentence) {
  if (!ssid || !ssid[0]) return false;
  if (!LittleFS.begin(true)) { Serial.println("LittleFS mount failed"); return false; }

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, pass);
  Serial.print("WiFi connecting");
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) { delay(300); Serial.print("."); }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi failed — falling back to offline Talkie");
    WiFi.mode(WIFI_OFF);
    return false;
  }
  Serial.print("WiFi OK, IP ");
  Serial.println(WiFi.localIP());

  // True calendar date for the Sentence of the Day.
  configTime(gmtOffset, daylightOffset, "pool.ntp.org");
  struct tm tm;
  bool ntpOk = getLocalTime(&tm, 5000);
  if (ntpOk) {
    Serial.printf("Date: %04d-%02d-%02d (yday %d)\n",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_yday);
  } else {
    Serial.println("NTP failed — quote will still be today's from the API");
  }

  String sentence;
#if USE_CURATED_SENTENCES
  // Default: no ZenQuotes fetch at all — pick today's curated
  // sentence by calendar day. WiFi was only needed for the date.
  if (ntpOk) {
    sentence = CURATED_SENTENCES[tm.tm_yday % CURATED_COUNT];
    Serial.print("Curated sentence: "); Serial.println(sentence);
  } else {
    Serial.println("NTP failed — falling back to boot rotation");
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    return false;
  }
#else
  // ZenQuotes mode: fresh quote of the day, free, no key.
  // ~5 req / 30 s on free tier. Only kept if it reads like a plain
  // typing sentence; otherwise today's curated sentence instead.
  {
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    http.begin(client, "https://zenquotes.io/api/today");
    int code = http.GET();
    Serial.printf("ZenQuotes /today -> HTTP %d\n", code);
    if (code == 200) {
      String body = http.getString();
      JsonDocument doc;
      if (!deserializeJson(doc, body) && doc.is<JsonArray>() && doc.size() > 0) {
        sentence = wifiSanitizeSentence(doc[0]["q"].as<String>());
        Serial.print("Quote: "); Serial.println(sentence);
        if (!wifiIsPlainSentence(sentence)) {
          Serial.println("Quote failed plain-sentence filter — using curated fallback");
          sentence = ntpOk ? CURATED_SENTENCES[tm.tm_yday % CURATED_COUNT] : String("");
        }
      }
    }
    http.end();
  }
#endif

  bool ok = false;
  if (sentence.length() >= 15) {
    outSentence = sentence;
#if USE_SPEAKER
    ok = wifiDownloadTts(sentence, "/sotd.mp3");
    // Cache the two result phrases too, so results also speak naturally.
    wifiDownloadTts("Good work", "/good.mp3");
    wifiDownloadTts("Try again", "/try.mp3");
#else
    // No speaker fitted: fresh sentence text only, no MP3 downloads.
    ok = true;
#endif
  }
  if (!ok) Serial.println("WiFi sentence failed — falling back to offline sentence");

  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);  // radio now free for Classic Bluetooth
  Serial.println("WiFi OFF — Bluetooth can start now");
  return ok;
}
