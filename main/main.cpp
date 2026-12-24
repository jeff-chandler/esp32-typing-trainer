// ESP32 Typing Trainer — ESP-IDF port (Arduino as ESP-IDF component)
// ----------------------------------------------------------------------
// Board: Cheap Yellow Display ESP32-2432S028R (ORIGINAL ESP32 only.
//   An S3/C3/C6 cannot do this — they have no Classic Bluetooth radio.)
// Keyboard: Logitech K810 — Bluetooth 3.0 Classic, NOT BLE.
// Speaker: CYD amp on GPIO26 (SC8002B) into the 2-pin JST P4 header;
//   plug in an external 8 ohm, 1 W speaker (no built-in speaker).
//
// Why this port exists: the Arduino/PlatformIO build (platform
// espressif32 8.0.0, Arduino-ESP32 3.x) FAILS AT LINK — its prebuilt
// Bluedroid was built WITHOUT Classic HID host, so esp_bt_hid_host_*
// symbols do not exist in it. Here ESP-IDF is built from source with
// CONFIG_BT_HID_HOST_ENABLED, and the trainer uses Espressif's own
// esp_hid_host API (esp_hidh.h / esp_hid_gap.h, as in
// examples/bluetooth/esp_hid_host). Arduino is kept as an ESP-IDF
// component so LovyanGFX, Talkie, ESP8266Audio, WiFi and LittleFS
// survive unchanged.
//
// Flow: on boot it announces + shows the Sentence of the Day,
// you type it on the K810, it tracks WPM + accuracy live,
// then speaks your result. Enter = next (random-word) lesson,
// Esc = hear + retype the Sentence of the Day.
//
// Pairing the K810 (once):
//   1. Forget the K810 on your phone / PC first.
//   2. On the K810: press the Bluetooth connect button on the
//      bottom, then press one Easy-Switch key (F1/F2/F3) — pick one
//      slot just for the trainer and stick to it.
//   3. The ESP32 scans, sees "Logitech K810", connects. If a PIN /
//      passkey is needed, the TFT shows it — type that code on the
//      K810 itself, then Enter. (Legacy PIN: "1234", the fixed code
//      the example gap handler replies with. SSP: the 6-digit
//      passkey the host displays.)
//   4. Pairing is stored in NVS, so it should auto-reconnect after.
//
// Status: v1.0.0 release build verified on hardware 2026-12-19
// (runtime WiFi setup, K810 pairing, typing, sentence fetch).
// Speaker/TTS remains untested: USE_SPEAKER is 0 and the two DAC
// patches (Talkie DAC_PIN 25->26; ESP8266Audio mono DAC CH0->CH1)
// are untested guesses. Google TTS is unofficial and can break or
// rate-limit; the Talkie fallback is in the code.

#include <Arduino.h>
#include <Preferences.h>
// Keep Classic BT memory: Arduino's initArduino() releases BT controller
// memory for any mode no library claims. Without this include, it frees
// Classic BT at boot and esp_bt_controller_init() later fails with 259
// (ESP_ERR_INVALID_STATE), aborting in classicBtInit() -> boot loop.
// Found on hardware 2026-12-01. This header's constructor sets
// _btClassicLibraryInUse = true before app_main().
#include "esp32-hal-alloc-bt-classic-mem.h"
#include <WiFi.h>
#include <time.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

// Classic HID host — Espressif's esp_hid_host API (source-built
// Bluedroid, CONFIG_BT_HID_HOST_ENABLED). esp_hid_gap.c/.h in this
// folder are copied from examples/bluetooth/esp_hid_host (CC0).
#include "esp_hidh.h"
#include "esp_hid_gap.h"
#include "nvs_flash.h"

// Offline speech (fallback)
#include <Talkie.h>
#include "Vocab_US_TI99.h"

// WiFi speech: natural Google TTS + fresh daily quote.
// Set USE_WIFI_TTS 1 and fill in WIFI_SSID / WIFI_PASS below.
// With WiFi, boot does WiFi FIRST (fetch + cache MP3s), then WiFi OFF,
// then Classic BT ON — never both at once (one shared 2.4 GHz radio).
// With USE_WIFI_TTS 0, or WiFi blank / failed, it falls back to Talkie.
#define USE_WIFI_TTS 1
// No speaker fitted (decided 2026-12-02): the trainer is silent.
// WiFi still fetches the fresh daily sentence text; MP3 downloads
// and all speech (Talkie + MP3 playback) are skipped. Set to 1 to
// re-enable audio — needs a speaker on the CYD P4 header (GPIO26).
#define USE_SPEAKER 0
// Plain sentences (decided from Jeff's 2026-12-02 test: ZenQuotes
// quotes were "somewhat nonsensical" for typing practice).
// 1 = curated list in wifi_tts.h, rotated by calendar day via NTP.
// 0 = ZenQuotes /today, kept only if it passes the plain-sentence
// filter in wifi_tts.h, with a curated sentence as fallback.
#define USE_CURATED_SENTENCES 1
#if USE_WIFI_TTS
#include "wifi_tts.h"
#define WIFI_SETUP_AP_NAME "TypingTrainer-Setup"
#include "wifi_config.h"
#endif

// ---- config -------------------------------------------------------
// WiFi credentials are normally entered at runtime: on first boot
// the board starts a "TypingTrainer-Setup" network — join it with a
// phone and open http://192.168.4.1. To redo it, press BOOT when
// the screen prompts just after power-on (holding BOOT during
// power-on enters download mode instead). These compile-time values are only an override for local
// builds; leave them empty in anything you publish.
static const char *WIFI_SSID = "";
static const char *WIFI_PASS = "";
// POSIX timezone with US DST rules (EST5EDT: DST from the second
// Sunday in March to the first Sunday in November). configTime()
// with fixed offsets has no transition rules. Adjust for your zone.
static const char *TIME_ZONE = "EST5EDT,M3.2.0,M11.1.0";
#if USE_WIFI_TTS
static bool wifiTtsReady = false;
static String wifiSentenceText;
#endif

// Pairing code shown on the TFT. Defined here, set by esp_hid_gap.c
// (PIN_REQ / KEY_NOTIF handlers) when the K810 asks for a code.
extern "C" {
char g_pin_to_show[16] = "";
volatile bool g_pin_ready = false;
}

// ---- display: CYD panel -------------------------------------------
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ILI9341 _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Light_PWM _light;
public:
  LGFX() {
    auto cfg = _bus.config();
    cfg.spi_host = VSPI_HOST; cfg.spi_mode = 0;
    cfg.freq_write = 40000000; cfg.freq_read = 16000000;
    cfg.spi_3wire = false; cfg.use_lock = true; cfg.dma_channel = 1;
    cfg.pin_sclk = 14; cfg.pin_mosi = 13; cfg.pin_miso = 12; cfg.pin_dc = 2;
    _bus.config(cfg); _panel.setBus(&_bus);
    auto pcfg = _panel.config();
    pcfg.pin_cs = 15; pcfg.pin_rst = -1; pcfg.pin_busy = -1;
    pcfg.memory_width = 240; pcfg.memory_height = 320;
    pcfg.panel_width = 240; pcfg.panel_height = 320;
    pcfg.offset_x = 0; pcfg.offset_y = 0;
    pcfg.dummy_read_pixel = 8; pcfg.dummy_read_bits = 1;
    pcfg.readable = true; pcfg.invert = false; pcfg.rgb_order = false;
    pcfg.dlen_16bit = false; pcfg.bus_shared = true;
    _panel.config(pcfg);
    auto lcfg = _light.config();
    lcfg.pin_bl = 21; lcfg.invert = false; lcfg.freq = 44100; lcfg.pwm_channel = 7;
    _light.config(lcfg); _panel.setLight(&_light);
    setPanel(&_panel);
  }
};
static LGFX tft;
static Talkie voice;
static Preferences prefs;

// ---- HID key codes --------------------------------------------------
#define HID_KEY_ENTER      0x28
#define HID_KEY_ESCAPE     0x29
#define HID_KEY_BACKSPACE  0x2A
#define HID_KEY_TAB        0x2B
#define HID_KEY_SPACE      0x2C
#define HID_KEY_CAPSLOCK   0x39
#define HID_MOD_LSHIFT 0x02
#define HID_MOD_RSHIFT 0x20

// ---- Classic HID host plumbing (esp_hid_host API) --------------------
struct KeyEvent { uint8_t hid; uint8_t modifiers; bool pressed; };
static QueueHandle_t keyQueue = nullptr;
static volatile bool btConnected = false;
static volatile bool btFound = false;
static uint8_t prevReport[8] = {0};
static uint8_t prevModifiers = 0;

static char hidToAscii(uint8_t hid, bool shift) {
  if (hid >= 0x04 && hid <= 0x1D) return (char)('a' + (hid - 0x04) + (shift ? ('A' - 'a') : 0));
  if (hid >= 0x1E && hid <= 0x27) {
    const char *noShift = "1234567890";
    const char *withShift = "!@#$%^&*()";
    return shift ? withShift[hid - 0x1E] : noShift[hid - 0x1E];
  }
  if (hid == HID_KEY_SPACE) return ' ';
  if (hid == 0x2D) return shift ? '_' : '-';
  if (hid == 0x2E) return shift ? '+' : '=';
  if (hid == 0x2F) return shift ? '{' : '[';
  if (hid == 0x30) return shift ? '}' : ']';
  if (hid == 0x31) return shift ? '|' : '\\';
  if (hid == 0x33) return shift ? ':' : ';';
  if (hid == 0x34) return shift ? '"' : '\'';
  if (hid == 0x35) return shift ? '~' : '`';
  if (hid == 0x36) return shift ? '<' : ',';
  if (hid == 0x37) return shift ? '>' : '.';
  if (hid == 0x38) return shift ? '?' : '/';
  return 0;
}

static void queueKey(uint8_t hid, uint8_t mods, bool pressed) {
  if (!keyQueue) return;
  KeyEvent e{hid, mods, pressed};
  xQueueSend(keyQueue, &e, 0);
}

// Classic HID keyboard report: [0]=modifiers, [1]=reserved,
// [2..7]=pressed keys. Diff against the previous report to get
// press/release edges.
static void handleHidReport(const uint8_t *data, size_t len) {
  if (len < 8) return;
  uint8_t mods = data[0];
  if (mods != prevModifiers) {
    // Modifier-only change (Shift press/release) — track it, no key event.
    prevModifiers = mods;
  }
  for (int i = 2; i < 8; i++) {
    uint8_t k = data[i];
    if (k == 0 || k == 0x01) continue;  // 0x01 = rollover error
    bool wasDown = false;
    for (int j = 2; j < 8; j++) if (prevReport[j] == k) wasDown = true;
    if (!wasDown) queueKey(k, mods, true);
  }
  for (int i = 2; i < 8; i++) {
    uint8_t k = prevReport[i];
    if (k == 0 || k == 0x01) continue;
    bool stillDown = false;
    for (int j = 2; j < 8; j++) if (data[j] == k) stillDown = true;
    if (!stillDown) queueKey(k, mods, false);
  }
  memcpy(prevReport, data, 8);
}

// esp_hid_host event callback (esp_event style, as in the example).
static void hidh_callback(void *handler_args, esp_event_base_t base, int32_t id, void *event_data) {
  (void)handler_args; (void)base;
  esp_hidh_event_t event = (esp_hidh_event_t)id;
  esp_hidh_event_data_t *param = (esp_hidh_event_data_t *)event_data;
  switch (event) {
    case ESP_HIDH_OPEN_EVENT: {
      btConnected = (param->open.status == ESP_OK);
      if (btConnected) g_pin_ready = false;
      Serial.println(btConnected ? "K810 connected" : "K810 open failed");
      break;
    }
    case ESP_HIDH_CLOSE_EVENT:
      btConnected = false;
      memset(prevReport, 0, sizeof(prevReport));
      Serial.println("K810 disconnected - will rescan");
      break;
    case ESP_HIDH_INPUT_EVENT:
      // Keyboard reports only; the K810 may also send consumer
      // (media-key) reports, which are a different shape.
      if (param->input.usage == ESP_HID_USAGE_KEYBOARD) {
        handleHidReport(param->input.data, param->input.length);
      }
      break;
    case ESP_HIDH_BATTERY_EVENT:
      Serial.printf("K810 battery: %d%%\n", param->battery.level);
      break;
    default:
      break;
  }
}

// Persistent scan task: find the K810, open it, and re-scan if it
// disconnects. esp_hid_scan() blocks for the scan duration, so this
// runs in its own task (as in the example's hid_demo_task).
static void hidScanTask(void *pvParameters) {
  (void)pvParameters;
  for (;;) {
    if (!btConnected) {
      size_t results_len = 0;
      esp_hid_scan_result_t *results = NULL;
      Serial.println("Scanning for Logitech K810...");
      esp_err_t err = esp_hid_scan(5, &results_len, &results);
      if (err == ESP_OK && results_len > 0) {
        esp_hid_scan_result_t *r = results;
        esp_hid_scan_result_t *match = NULL;
        while (r) {
          Serial.printf("  BT found: '%s' transport=%d\n",
                        r->name ? r->name : "", (int)r->transport);
          if (r->transport == ESP_HID_TRANSPORT_BT && r->name &&
              strstr(r->name, "K810")) {
            match = r;
            break;
          }
          r = r->next;
        }
        if (match) {
          btFound = true;
          Serial.println("Opening K810...");
          esp_hidh_dev_open(match->bda, match->transport, match->ble.addr_type);
          // Give the OPEN event up to 10 s to arrive.
          for (int i = 0; i < 100 && !btConnected; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
          }
        }
        esp_hid_scan_results_free(results);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(2000));
  }
}

static void classicBtInit() {
  // esp_hid_gap_init() (in esp_hid_gap.c) initialises the BT
  // controller + Bluedroid + GAP, including the PIN / SSP handlers
  // that surface the pairing code via g_pin_to_show.
  ESP_ERROR_CHECK(esp_hid_gap_init(HID_HOST_MODE));
  esp_hidh_config_t config = {
    .callback = hidh_callback,
    .event_stack_size = 4096,
    .callback_arg = NULL,
  };
  ESP_ERROR_CHECK(esp_hidh_init(&config));
  xTaskCreate(&hidScanTask, "hid_scan", 6 * 1024, NULL, 2, NULL);
  Serial.println("Classic BT HID host started - scanning for K810");
}

// ---- Sentence of the Day --------------------------------------------
// Talkie TI-99 vocab only has ~360 words (spt_*). Every word below
// was checked against Vocab_US_TI99.h — do NOT add a word without
// checking it exists there, or Talkie has nothing to say for it.
static const uint8_t *SOTD_0[] = {spt_HELLO, spt_PLEASE, spt_TYPE, spt_THE, spt_WORD};
static const uint8_t *SOTD_1[] = {spt_LEARN, spt_TO, spt_READ, spt_AND, spt_WRITE};
static const uint8_t *SOTD_2[] = {spt_PLEASE, spt_TRY, spt_AGAIN, spt_TO, spt_TYPE, spt_THE, spt_WORD};
static const uint8_t *SOTD_3[] = {spt_MAKE, spt_TIME, spt_TO, spt_PLAY};
static const uint8_t *SOTD_4[] = {spt_READ, spt_THE, spt_FIRST, spt_WORD};
static const uint8_t *SOTD_5[] = {spt_YOU, spt_CAN, spt_LEARN, spt_TO, spt_TYPE};
static const uint8_t *SOTD_6[] = {spt_LOOK, spt_AT, spt_THE, spt_WORD, spt_AND, spt_SAY, spt_THE, spt_WORD};
static const uint8_t *SOTD_7[] = {spt_PLEASE, spt_START, spt_TO, spt_TYPE, spt_NOW};
static const uint8_t *SOTD_8[] = {spt_THE, spt_FIRST, spt_WORD, spt_IS, spt_GOOD};
static const uint8_t * const * SOTD_WORDS[] = {SOTD_0, SOTD_1, SOTD_2, SOTD_3, SOTD_4, SOTD_5, SOTD_6, SOTD_7, SOTD_8};
static const uint8_t SOTD_LEN[] = {5, 5, 7, 4, 4, 5, 8, 5, 5};
static const char *SOTD_TEXT[] = {
  "hello please type the word",
  "learn to read and write",
  "please try again to type the word",
  "make time to play",
  "read the first word",
  "you can learn to type",
  "look at the word and say the word",
  "please start to type now",
  "the first word is good",
};
static const int SOTD_COUNT = 9;
static int sotdIndex = 0;

static int pickSentenceOfDay() {
  // Curated sentences rotate by calendar day; the 9 Talkie sentences
  // rotate the same way when ZenQuotes mode is selected.
  const int count = USE_CURATED_SENTENCES ? CURATED_COUNT : SOTD_COUNT;
  String ssid = WIFI_SSID, pass = WIFI_PASS;
#if USE_WIFI_TTS
  if (!ssid.length()) wifiConfigLoad(ssid, pass);
#endif
  if (ssid.length()) {
    WiFi.begin(ssid.c_str(), pass.c_str());
    unsigned long t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 8000) delay(200);
    if (WiFi.status() != WL_CONNECTED) {
      // Failed: turn WiFi fully off so it does not share the radio
      // with Classic Bluetooth once that starts.
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
    } else {
      configTzTime(TIME_ZONE, "pool.ntp.org");
      struct tm tm;
      if (getLocalTime(&tm, 5000)) {
        int idx = tm.tm_yday % count;
        WiFi.disconnect(true);
        Serial.printf("SOTD from NTP: yday %d -> %d\n", tm.tm_yday, idx);
        return idx;
      }
      WiFi.disconnect(true);
    }
  }
  // No WiFi / no NTP: rotate on each boot, saved in NVS.
  int idx = prefs.getInt("sotd_idx", 0) % count;
  prefs.putInt("sotd_idx", idx + 1);
  Serial.printf("SOTD from boot rotation: %d\n", idx);
  return idx;
}

static void speakSentenceOfDay() {
#if !USE_SPEAKER
  return;  // no speaker fitted — silent trainer
#endif
#if USE_WIFI_TTS && USE_SPEAKER
  if (wifiTtsReady) { wifiPlayMp3("/sotd.mp3"); return; }
#endif
  // Talkie word lists only cover the 9 offline SOTD sentences, which
  // are not the curated ones — never speak a different sentence than
  // the one on screen.
  if (USE_CURATED_SENTENCES || sotdIndex >= SOTD_COUNT) return;
  for (int i = 0; i < SOTD_LEN[sotdIndex]; i++) {
    voice.say(SOTD_WORDS[sotdIndex][i]);
  }
}
static void speakResult(float wpm, float acc) {
#if !USE_SPEAKER
  (void)wpm; (void)acc;
  return;  // no speaker fitted — silent trainer
#endif
#if USE_WIFI_TTS && USE_SPEAKER
  if (wifiTtsReady) { wifiPlayMp3(acc >= 90 ? "/good.mp3" : "/try.mp3"); return; }
#endif
  if (acc >= 90) { voice.say(spt_GOOD); voice.say(spt_WORK); }
  else { voice.say(spt_TRY); voice.say(spt_AGAIN); }
  (void)wpm;
}

// ---- trainer state ---------------------------------------------------
static const char *WORDS[] = {
  "the","be","of","and","a","to","in","he","have","it","that","for","they",
  "with","as","not","on","she","at","by","this","we","you","do","but","from",
  "or","which","one","would","all","will","there","say","who","make","when",
  "can","more","if","no","man","out","other","so","what","time","up","go",
  "about","than","into","could","state","only","new","year","some","take",
  "come","these","know","see","use","get","like","then","first","any","work",
  "now","may","such","give","over","think","most","even","find","day","also",
  "after","way","many","must","look","before","great","back","through","long",
  "where","much","should","well","people","down","own","just","because",
  "good","each","those","feel","seem","how","high","too","place","little",
  "world","very","still","nation","hand","old","life","tell","write","become",
  "here","show","house","both","between","need","mean","call","develop",
  "under","last","right","move","thing","general","school","never","same",
  "another","begin","while","number","part","turn","real","leave","might",
  "want","point","form","off","child","few","small","since","against","ask",
  "late","home","interest","large","person","end","open","public","follow",
  "during","present","without","again","hold","govern","around","possible",
  "head","consider","word","program","problem","however","lead","system",
  "set","order","eye","plan","run","keep","face","fact","group","play",
  "stand","increase","early","course","change","help","line"
};
static const int WORD_COUNT = sizeof(WORDS) / sizeof(WORDS[0]);

static bool capsLockActive = false;
static uint8_t currentModifiers = 0;
static String targetText;
static String typedText;
static unsigned long startMs = 0;
static bool started = false;
static bool finished = false;
static bool isSotdLesson = true;
static float bestWpm = 0;
static float lastWpm = 0;

static float liveWpm() {
  if (!started) return 0;
  // Count matches in the current typed text, so deleting and
  // retyping a correct letter cannot inflate WPM (or the saved best).
  int correct = 0;
  for (int i = 0; i < (int)typedText.length() && i < (int)targetText.length(); i++)
    if (typedText[i] == targetText[i]) correct++;
  if (correct == 0) return 0;
  float mins = (millis() - startMs) / 60000.0f;
  return mins <= 0 ? 0 : (correct / 5.0f) / mins;
}
static float accuracy() {
  int total = typedText.length();
  if (total == 0) return 100;
  int wrong = 0;
  for (int i = 0; i < total && i < (int)targetText.length(); i++)
    if (typedText[i] != targetText[i]) wrong++;
  return 100.0f * (total - wrong) / total;
}
static void newRandomLesson() {
  targetText = "";
  for (int i = 0; i < 12; i++) {
    if (i) targetText += ' ';
    targetText += WORDS[random(WORD_COUNT)];
  }
  typedText = ""; started = false; finished = false; isSotdLesson = false;
}
static void loadSotdLesson() {
#if USE_WIFI_TTS
  if (wifiTtsReady && wifiSentenceText.length() >= 15) targetText = wifiSentenceText;
  else if (USE_CURATED_SENTENCES) targetText = CURATED_SENTENCES[sotdIndex];
  else targetText = SOTD_TEXT[sotdIndex];
#else
  targetText = USE_CURATED_SENTENCES ? CURATED_SENTENCES[sotdIndex] : SOTD_TEXT[sotdIndex];
#endif
  typedText = ""; started = false; finished = false; isSotdLesson = true;
}
static void finishLesson() {
  finished = true;
  lastWpm = liveWpm();
  if (lastWpm > bestWpm) { bestWpm = lastWpm; prefs.putFloat("bestWpm", bestWpm); }
  prefs.putFloat("lastWpm", lastWpm);
}

// ---- drawing ---------------------------------------------------------
// Full redraws (fillScreen) flicker, so typing updates only the
// characters that changed plus the top bar. drawScreen() is for
// state changes: connect, PIN, new lesson, finished.
static bool typingScreenActive = false;
static void drawScreen();

static void drawTopBar() {
  tft.setTextSize(1);
  tft.fillRect(0, 0, 320, 22, TFT_DARKGREY);
  tft.setTextColor(TFT_WHITE, TFT_DARKGREY);
  tft.setCursor(6, 7);
  tft.print(btConnected ? "K810: connected" : (btFound ? "K810: pairing..." : "K810: searching..."));
  tft.setCursor(160, 7);
  tft.printf("WPM %.0f  ACC %.0f%%", liveWpm(), accuracy());
  tft.setCursor(272, 7);
  tft.printf("BEST %.0f", bestWpm);
}

// Position of targetText[idx] under the word-wrap layout, or false
// if idx is past the end.
static bool charPosition(int idx, int &x, int &y) {
  const int CHARS_PER_LINE = 26, LINE_H = 28;
  y = 48;
  for (int start = 0; start < (int)targetText.length(); ) {
    int remaining = (int)targetText.length() - start;
    int len = min(CHARS_PER_LINE, remaining);
    if (remaining > CHARS_PER_LINE) {
      int brk = -1;
      for (int i = 0; i < CHARS_PER_LINE; i++)
        if (targetText[start + i] == ' ') brk = i;
      if (brk > 0) len = brk + 1;
    }
    if (idx >= start && idx < start + len) {
      x = 8 + (idx - start) * 12;
      return true;
    }
    y += LINE_H;
    start += len;
  }
  return false;
}

static void drawCharAt(int idx) {
  int x, y;
  if (!charPosition(idx, x, y)) return;
  tft.fillRect(x, y, 12, 22, TFT_BLACK);  // glyph cell + cursor line
  uint16_t col = TFT_WHITE;
  if (idx < (int)typedText.length())
    col = (typedText[idx] == targetText[idx]) ? TFT_GREEN : TFT_RED;
  tft.setTextSize(2);
  tft.setTextColor(col, TFT_BLACK);
  tft.setCursor(x, y);
  tft.print(targetText[idx]);
  if (idx == (int)typedText.length())
    tft.drawFastHLine(x, y + 18, 10, TFT_YELLOW);
}

// Incremental update after a keystroke changed typedText from
// prevLen to its current length: redraw only the affected
// characters (the typed one and the cursor), the top bar, and the
// "Typed:" line. No fillScreen, so no flicker.
static void updateTyping(int prevLen) {
  if (!typingScreenActive || finished || !btConnected) { drawScreen(); return; }
  int cur = (int)typedText.length();
  int lo = min(prevLen, cur), hi = max(prevLen, cur);
  for (int idx = lo; idx <= hi && idx < (int)targetText.length(); idx++)
    drawCharAt(idx);
  drawTopBar();
  tft.fillRect(8, 195, 304, 10, TFT_BLACK);
  tft.setTextSize(1); tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.setCursor(8, 195); tft.print("Typed: "); tft.print(typedText);
}

static void drawScreen() {
  typingScreenActive = false;
  tft.fillScreen(TFT_BLACK);
  drawTopBar();

  if (g_pin_ready && g_pin_to_show[0] && !btConnected) {
    tft.setTextSize(2); tft.setTextColor(TFT_YELLOW, TFT_BLACK);
    tft.setCursor(10, 60); tft.println("Type this PIN");
    tft.setCursor(10, 90); tft.println("on the K810:");
    tft.setTextSize(3); tft.setCursor(10, 125); tft.println(g_pin_to_show);
    tft.setTextSize(1); tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    tft.setCursor(10, 165); tft.println("then press Enter on the K810.");
    return;
  }
  if (!btConnected) {
    tft.setTextSize(2); tft.setTextColor(TFT_YELLOW, TFT_BLACK);
    tft.setCursor(10, 60); tft.println("Put K810 in");
    tft.setCursor(10, 90); tft.println("pairing mode:");
    tft.setTextSize(1); tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    tft.setCursor(10, 130); tft.println("Bottom connect button,");
    tft.setCursor(10, 150); tft.println("then F1 / F2 / F3 (one slot).");
    tft.setCursor(10, 170); tft.println("Forget it on phone/PC first.");
    return;
  }
  if (finished) {
    tft.setTextColor(TFT_GREEN, TFT_BLACK); tft.setTextSize(3);
    tft.setCursor(70, 50); tft.println("Done!");
    tft.setTextSize(2); tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setCursor(30, 100); tft.printf("WPM: %.0f   ACC: %.0f%%", lastWpm, accuracy());
    tft.setCursor(30, 130); tft.printf("Best: %.0f WPM", bestWpm);
    tft.setTextSize(1); tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    tft.setCursor(30, 170); tft.println("Enter = next lesson   Esc = replay sentence");
    return;
  }
  // Phase + target text
  tft.setTextSize(1); tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.setCursor(8, 30);
  tft.print(isSotdLesson ? "SENTENCE OF THE DAY - type it:" : "TYPE IT:");
  const int CHARS_PER_LINE = 26, LINE_H = 28;
  int y = 48;
  tft.setTextSize(2);
  // Wrap on word boundaries: break at the last space that fits, so
  // words are not split across lines. A word longer than a line is
  // hard-broken. Segment indices map straight into targetText.
  for (int start = 0; start < (int)targetText.length(); ) {
    int remaining = (int)targetText.length() - start;
    int len = min(CHARS_PER_LINE, remaining);
    if (remaining > CHARS_PER_LINE) {
      int brk = -1;
      for (int i = 0; i < CHARS_PER_LINE; i++)
        if (targetText[start + i] == ' ') brk = i;
      if (brk > 0) len = brk + 1;  // keep the trailing space on this line
    }
    for (int i = 0; i < len; i++) {
      int idx = start + i;
      uint16_t col = TFT_WHITE;
      if (idx < (int)typedText.length())
        col = (typedText[idx] == targetText[idx]) ? TFT_GREEN : TFT_RED;
      tft.setTextColor(col, TFT_BLACK);
      tft.setCursor(8 + i * 12, y);
      tft.print(targetText[idx]);
      if (idx == (int)typedText.length()) tft.drawFastHLine(8 + i * 12, y + 18, 10, TFT_YELLOW);
    }
    y += LINE_H;
    start += len;
  }
  tft.drawFastHLine(0, 185, 320, TFT_DARKGREY);
  tft.setTextSize(1); tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.setCursor(8, 195); tft.print("Typed: "); tft.print(typedText);
  tft.setCursor(8, 215); tft.print("Enter=next  Esc=replay  Bksp=fix");
  typingScreenActive = true;
}

// ---- key handling (from Classic HID queue) ----------------------------
static void handleKeyPress(uint8_t key, uint8_t mods) {
  currentModifiers = mods;
  if (key == HID_KEY_CAPSLOCK) { capsLockActive = !capsLockActive; return; }
  if (key == HID_KEY_ESCAPE) {
    loadSotdLesson(); drawScreen();
    speakSentenceOfDay();  // replay it
    return;
  }
  if (finished) {
    if (key == HID_KEY_ENTER) { newRandomLesson(); drawScreen(); }
    return;
  }
  if (key == HID_KEY_BACKSPACE) {
    int prevLen = (int)typedText.length();
    if (typedText.length() > 0) typedText.remove(typedText.length() - 1);
    updateTyping(prevLen); return;
  }
  if (key == HID_KEY_ENTER) {
    if ((int)typedText.length() >= (int)targetText.length()) {
      finishLesson(); drawScreen(); speakResult(lastWpm, accuracy());
    } else newRandomLesson();
    drawScreen(); return;
  }
  if (key == HID_KEY_TAB || key >= 0x3A) return;  // F-keys etc.
  bool isShift = (mods & (HID_MOD_LSHIFT | HID_MOD_RSHIFT)) != 0;
  bool isLetter = (key >= 0x04 && key <= 0x1D);
  char c = hidToAscii(key, isLetter ? (isShift ^ capsLockActive) : isShift);
  if (c == 0) return;
  if ((int)typedText.length() >= (int)targetText.length()) return;
  if (!started) { started = true; startMs = millis(); }
  int prevLen = (int)typedText.length();
  typedText += c;
  Serial.print(c);
  if ((int)typedText.length() >= (int)targetText.length()) {
    finishLesson(); drawScreen(); speakResult(lastWpm, accuracy());
  } else updateTyping(prevLen);
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\nESP32 Typing Trainer (ESP-IDF) - K810 Classic BT + speaker");

  // NVS first: Bluedroid bond storage and Arduino Preferences both need it.
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  randomSeed(esp_random());
  prefs.begin("typing", false);
  bestWpm = prefs.getFloat("bestWpm", 0);
  lastWpm = prefs.getFloat("lastWpm", 0);

  tft.init(); tft.setRotation(1); tft.setBrightness(255); tft.fillScreen(TFT_BLACK);

  keyQueue = xQueueCreate(32, sizeof(KeyEvent));

#if USE_WIFI_TTS
  // WiFi FIRST, then WiFi OFF, then Bluetooth. Never both at once.
  {
    String ssid, pass;
    bool hasSaved = wifiConfigLoad(ssid, pass);
    bool forceSetup = false;
    if (WIFI_SSID[0] || hasSaved) {
      // Only prompt when setup would otherwise be skipped.
      // BOOT is GPIO0: it must be pressed after normal boot,
      // never held during power-on (download mode).
      tft.fillScreen(TFT_BLACK);
      tft.setTextSize(2);
      tft.setTextColor(TFT_WHITE, TFT_BLACK);
      tft.setCursor(10, 80);  tft.println("Press BOOT now");
      tft.setCursor(10, 110); tft.println("to change WiFi");
      tft.setTextSize(1);
      tft.setCursor(10, 150); tft.println("(3 seconds, then");
      tft.setCursor(10, 165); tft.println(" normal start)");
      forceSetup = wifiConfigBootButtonPressedWithin(3000);
    }
    if (forceSetup || (!WIFI_SSID[0] && !hasSaved)) {
      tft.fillScreen(TFT_BLACK);
      tft.setTextSize(2);
      tft.setTextColor(TFT_WHITE, TFT_BLACK);
      tft.setCursor(10, 40);  tft.println("WiFi setup");
      tft.setTextSize(1);
      tft.setCursor(10, 80);  tft.println("Join WiFi network:");
      tft.setCursor(10, 95);  tft.println("  TypingTrainer-Setup");
      tft.setCursor(10, 115); tft.println("Then open:");
      tft.setCursor(10, 130); tft.println("  http://192.168.4.1");
      tft.setCursor(10, 155); tft.println("Enter your home WiFi");
      tft.setCursor(10, 170); tft.println("name and password.");
      tft.setCursor(10, 195); tft.println("(waits 3 min, then");
      tft.setCursor(10, 210); tft.println(" continues offline)");
    }
    if (wifiConfigResolve(WIFI_SSID, WIFI_PASS, forceSetup, ssid, pass)) {
      wifiTtsReady = wifiCacheSentenceOfDay(ssid.c_str(), pass.c_str(),
                                            TIME_ZONE, wifiSentenceText);
    }
  }
#endif
  if (
#if USE_WIFI_TTS
      !wifiTtsReady &&
#endif
      true) {
    sotdIndex = pickSentenceOfDay();  // offline fallback (Talkie vocab)
  }
  loadSotdLesson();
  drawScreen();

  // Announce the sentence first, then wait for typing.
  // Playback is blocking here on purpose — you hear it, then type it.
  speakSentenceOfDay();
  drawScreen();

  classicBtInit();
  Serial.println("Scanning for K810 — put it in pairing mode (see TFT).");
}

void loop() {
  KeyEvent e;
  while (xQueueReceive(keyQueue, &e, 0) == pdTRUE) {
    if (e.pressed) handleKeyPress(e.hid, e.modifiers);
    else if (e.hid == HID_KEY_CAPSLOCK) { /* release ignored */ }
  }
  // Live WPM refresh once a second while typing
  static unsigned long lastRefresh = 0;
  static bool wasConn = false;
  static bool wasPin = false;
  if (btConnected != wasConn) { wasConn = btConnected; if (btConnected) g_pin_ready = false; drawScreen(); }
  if ((g_pin_ready && g_pin_to_show[0]) != wasPin) { wasPin = g_pin_ready && g_pin_to_show[0]; drawScreen(); }
  if (started && !finished && millis() - lastRefresh > 1000) {
    lastRefresh = millis();
    if (typingScreenActive) drawTopBar(); else drawScreen();
  }
  delay(10);
}
