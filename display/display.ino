//display controller: touchscreen, reminders, notes and AI responses
#include <Arduino.h>
#include "RobiMedicineTypes.h"
#include <TFT_eSPI.h>
#include <TAMC_GT911.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <sys/time.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

//Wi-Fi settings and weather URL
//Wi-Fi credentials are stored in Preferences
const char* weatherUrl =
  "https://api.open-meteo.com/v1/forecast"
  "?latitude=59.4370&longitude=24.7536"
  "&current=temperature_2m,relative_humidity_2m,"
  "apparent_temperature,is_day,weather_code,wind_speed_10m"
  "&timezone=Europe%2FTallinn";

//Touchscreen and display setup
TFT_eSPI screen;
TAMC_GT911 touch(
  33, 32, 21, 25,
  320, 480
);
const int backlightPin = 27;
const int screenRxPin = 22;
TFT_eSprite animation(&screen);
TFT_eSprite clockDigit(&screen);

bool animationReady = false;
bool clockDigitReady = false;

int animationWidth = 0;
int animationHeight = 0;

//Interface colours
const uint16_t bg = 0x0841;
const uint16_t panel = 0x10E4;
const uint16_t border = 0x2947;
const uint16_t white = TFT_WHITE;
const uint16_t muted = 0xBDF7;
const uint16_t orange = 0xFD20;
const uint16_t cyan = 0x4DFF;
const uint16_t green = 0x57B0;
const uint16_t pink = 0xF38F;
const uint16_t weatherTop = 0x194D;
const uint16_t weatherBottom = 0x080F;

//Main pages and interface states

enum Page {
  PAGE_CLOCK,
  PAGE_WEATHER,
  PAGE_ROOM,
  PAGE_HEALTH,
  PAGE_CALENDAR,
  PAGE_NOTES,
  PAGE_TOOLS,
  PAGE_MEDICINES,
  PAGE_SETTINGS
};
Page currentPage = PAGE_CLOCK;
const int pageCount = 9;

//View mode - 0=page, 1=listening, 2=thinking, 3=reader, 4=delete, 5=menu.
int viewMode = 0;

bool stopwatchMode=false, timerRunning=false, watchRunning=false;
bool timerAlert=false;
uint64_t timerMs=300000, watchMs=0;
uint32_t toolsTick=0;
String toolsCache;
void drawTools();
void paintTools(bool force);
void tickTools();
void tapTools(int x,int y);

//Sensor readings received from the second ESP32
float roomTemperature = NAN;
float roomHumidity = NAN;
float roomLight = NAN;

int heartRate = -1;
int oxygen = -1;

uint32_t climateAt = 0;
uint32_t lightAt = 0;
uint32_t healthAt = 0;
bool climateReceived = false;
bool lightReceived = false;
bool healthReceived = false;

//Clock and calendar data

struct tm localClock = {};
bool clockReady = false;
uint32_t lastClockAt = 0;
uint32_t lastPaintAt = 0;
uint32_t lastAnimationAt = 0;
uint32_t lastWifiRetryAt = 0;

String previousClock;
String previousDate;

int previousColon = -1;

int calendarYear = 2026;
int calendarMonth = 1;
int selectedDay = 0;

bool calendarInitialized = false;

const char* monthNames[] = {
  "January", "February", "March", "April",
  "May", "June", "July", "August",
  "September", "October", "November", "December"
};

//Weather data and background task

struct WeatherResult {
  bool valid;
  int status;
  float temperature;
  float feels;
  float humidity;
  float wind;
  int code;
  int isDay;
};
WeatherResult weather = {
  false, 0,
  NAN, NAN, NAN, NAN,
  -1, 1
};

QueueHandle_t weatherJobs = nullptr;
QueueHandle_t weatherResults = nullptr;
bool weatherBusy = false;
bool weatherRequested = false;
uint32_t lastWeatherRequestAt = 0;
bool lastWeatherRequestSucceeded = false;

String weatherMessage = "Waiting for WiFi";

//UART messages and AI responses

String uartBuffer;
String usbBuffer;

bool uartOverflow = false;
bool usbOverflow = false;

String incomingAnswer;
String lastAnswer;

bool receivingAnswer = false;
bool answerOverflow = false;
const size_t maxAnswerBytes = 4096;
uint32_t lastAnswerPartAt = 0;
uint32_t voiceStartedAt = 0;

//Text reader state

const int textColumns = 26;
const int textRows = 7;
const int maxTextLines = 160;
String readerLines[maxTextLines];

int readerLineCount = 0;
int readerPage = 0;
int readerPageCount = 1;

//Reader type - 1=AI answer, 2=saved note
int readerKind = 1;

int openedNote = -1;
bool answerSaved = false;
String readerMessage;

//Notes saved in permanent memory

Preferences noteStorage;
bool noteStorageReady = false;

const int maxNotes = 8;
const size_t maxNoteBytes = 1500;
struct Note {
  String text;
  String date;
};

Note notes[maxNotes];
int noteListPage = 0;
const int notesPerPage = 3;

//Touch input state

bool wasTouched = false;

int startX = 0;
int startY = 0;
int endX = 0;
int endY = 0;

String valueCache[10];

//Cyrillic font data.

/*
Robi Cyrillic bitmap glyphs, derived from DejaVu Sans Mono. Copyright 2003 by Bitstream, Inc. All Rights Reserved. Bitstream Vera is a trademark of Bitstream, Inc. DejaVu changes are in public domain.
Permission is hereby granted, free of charge, to any person obtaining a copy of the fonts accompanying this license ("Fonts") and associated documentation files (the "Font Software"), to reproduce and distribute the Font Software, including without
limitation the rights to use, copy, merge, publish, distribute, and/or sell copies of the Font Software, and to permit persons to whom the Font Software is furnished to do so, subject to the
following conditions:

The above copyright and trademark notices and this permission notice shall be included in all copies of one or more of the Font Software typefaces.
The Font Software may be modified, altered, or added to, and in particular the designs of glyphs or characters in the Fonts may be modified and additional glyphs or characters may be added to
the Fonts, only if the fonts are renamed to names not containing either the words "Bitstream" or the word "Vera".

This License becomes null and void to the extent applicable to Fonts or Font Software that has been modified and is distributed under the "Bitstream Vera" names.

The Font Software may be sold as part of a larger software package but no copy of one or more of the Font Software typefaces may be sold by itself.

THE FONT SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO ANY WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE
AND NONINFRINGEMENT OF COPYRIGHT, PATENT, TRADEMARK, OR OTHER RIGHT. IN NO EVENT SHALL BITSTREAM OR THE GNOME FOUNDATION BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, INCLUDING ANY
GENERAL, SPECIAL, INDIRECT, INCIDENTAL, OR CONSEQUENTIAL DAMAGES, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF THE USE OR INABILITY TO USE THE FONT SOFTWARE OR
FROM OTHER DEALINGS IN THE FONT SOFTWARE.

Except as contained in this notice, the names of Gnome, the Gnome Foundation, and Bitstream Inc., shall not be used in advertising or otherwise to promote the sale, use or other dealings in this
Font Software without prior written authorization from the Gnome Foundation or Bitstream Inc., respectively. For further information, contact: fonts at gnome dot org.
*/

const uint8_t russianFont[66][12] PROGMEM = {
{0,24,24,24,36,36,60,66,66,0,0,0},
{0,126,64,64,124,66,66,66,124,0,0,0},
{0,124,66,66,124,66,66,66,124,0,0,0},
{0,126,64,64,64,64,64,64,64,0,0,0},
{0,124,68,68,68,68,68,68,254,130,130,0},
{0,126,64,64,126,64,64,64,126,0,0,0},
{0,84,84,56,56,124,84,84,146,0,0,0},
{0,60,66,2,60,6,2,66,60,0,0,0},
{0,70,70,74,74,82,82,98,98,0,0,0},
{40,70,70,74,74,82,82,98,98,0,0,0},
{0,68,72,80,96,80,72,68,66,0,0,0},
{0,120,72,72,72,72,72,72,136,0,0,0},
{0,66,102,102,90,90,66,66,66,0,0,0},
{0,66,66,66,126,66,66,66,66,0,0,0},
{0,60,102,66,66,66,66,102,60,0,0,0},
{0,126,66,66,66,66,66,66,66,0,0,0},
{0,124,66,66,66,124,64,64,64,0,0,0},
{0,28,34,64,64,64,64,34,28,0,0,0},
{0,254,16,16,16,16,16,16,16,0,0,0},
{0,66,100,36,40,56,24,48,96,0,0,0},
{0,16,56,84,84,84,84,56,16,0,0,0},
{0,66,36,36,24,24,36,36,66,0,0,0},
{0,136,136,136,136,136,136,136,252,4,4,0},
{0,68,68,68,68,124,4,4,4,0,0,0},
{0,84,84,84,84,84,84,84,124,0,0,0},
{0,168,168,168,168,168,168,168,252,4,4,0},
{0,192,64,120,76,68,68,76,120,0,0,0},
{0,132,132,228,148,148,148,148,228,0,0,0},
{0,64,64,64,124,66,66,66,124,0,0,0},
{0,56,68,2,62,2,2,68,56,0,0,0},
{0,76,82,82,114,82,82,82,76,0,0,0},
{0,124,132,132,132,124,68,68,132,0,0,0},
{0,0,0,120,4,60,68,68,60,0,0,0},
{12,48,96,120,68,68,68,68,56,0,0,0},
{0,0,0,120,72,112,72,72,112,0,0,0},
{0,0,0,120,64,64,64,64,64,0,0,0},
{0,0,0,60,36,36,36,36,126,66,66,0},
{0,0,0,56,68,124,64,64,60,0,0,0},
{0,0,0,84,124,56,84,84,84,0,0,0},
{0,0,0,56,68,56,4,68,56,0,0,0},
{0,0,0,68,76,92,84,100,68,0,0,0},
{40,56,0,68,76,92,84,100,68,0,0,0},
{0,0,0,72,80,96,80,72,68,0,0,0},
{0,0,0,120,72,72,72,72,136,0,0,0},
{0,0,0,68,108,108,108,84,68,0,0,0},
{0,0,0,68,68,124,68,68,68,0,0,0},
{0,0,0,56,68,68,68,68,56,0,0,0},
{0,0,0,124,68,68,68,68,68,0,0,0},
{0,0,0,120,68,68,68,68,120,64,64,0},
{0,0,0,60,96,64,64,96,60,0,0,0},
{0,0,0,124,16,16,16,16,16,0,0,0},
{0,0,0,68,72,40,40,48,16,32,96,0},
{16,16,16,56,84,84,84,84,56,16,16,0},
{0,0,0,108,40,16,16,40,108,0,0,0},
{0,0,0,68,68,68,68,68,126,2,2,0},
{0,0,0,68,68,68,60,4,4,0,0,0},
{0,0,0,84,84,84,84,84,124,0,0,0},
{0,0,0,84,84,84,84,84,124,2,2,0},
{0,0,0,192,64,120,68,68,120,0,0,0},
{0,0,0,68,68,116,84,84,116,0,0,0},
{0,0,0,64,64,120,68,68,120,0,0,0},
{0,0,0,120,4,60,4,12,120,0,0,0},
{0,0,0,76,82,82,114,82,76,0,0,0},
{0,0,0,56,72,72,56,40,72,0,0,0},
{40,126,64,64,126,64,64,64,126,0,0,0},
{0,40,0,56,68,124,64,64,60,0,0,0}
};

//Function declarations

void drawPage();
void paintPage(bool force);
void drawReader();
void drawNotes();
void drawCalendar();
void drawMenu();
void closeOverlay();
void parseLine(String line);

//Text and Unicode drawing

void text(
  const String& s,
  int x,
  int y,
  int size,
  uint16_t color,
  uint8_t datum = TL_DATUM
) {
  screen.setTextFont(1);
  screen.setTextSize(size);
  screen.setTextDatum(datum);
  screen.setTextColor(color);

  screen.drawString(s, x, y);
}

uint32_t nextCharacter(const String& s, int& p) {
  if (p >= (int)s.length()) {
    return 0;
  }

  uint8_t c = (uint8_t)s[p++];

  if (c < 128) {
    return c;
  }

  int extra;
  uint32_t code;

  if ((c & 0xE0) == 0xC0) {
    extra = 1;
    code = c & 0x1F;
  }
  else if ((c & 0xF0) == 0xE0) {
    extra = 2;
    code = c & 0x0F;
  }
  else if ((c & 0xF8) == 0xF0) {
    extra = 3;
    code = c & 0x07;
  }
  else {
    return '?';
  }
  for (int i = 0; i < extra; i++) {
    if (p >= (int)s.length()) {
      return '?';
    }
    uint8_t b = (uint8_t)s[p];

    if ((b & 0xC0) != 0x80) {
      return '?';
    }

    p++;
    code = (code << 6) | (b & 0x3F);
  }
  return code;
}

int characterCount(const String& s) {
  int p = 0;
  int count = 0;

  while (p < (int)s.length()) {
    nextCharacter(s, p);
    count++;
  }
  return count;
}

String firstCharacters(const String& s, int limit) {
  int p = 0;
  int count = 0;

  while (
    p < (int)s.length() &&
    count < limit
  ) {
    nextCharacter(s, p);
    count++;
  }

  String result = s.substring(0, p);

  if (p < (int)s.length()) {
    result += "...";
  }
  return result;
}

void unicodeText(
  const String& s,
  int x,
  int y,
  int scale,
  uint16_t color
) {
  int p = 0;

  while (p < (int)s.length()) {
    uint32_t code = nextCharacter(s, p);

    int index = -1;

    if (code >= 0x0410 && code <= 0x044F) {
      index = code - 0x0410;
    }
    else if (code == 0x0401) {
      index = 64;
    }
    else if (code == 0x0451) {
      index = 65;
    }

    if (index >= 0) {
      for (int row = 0; row < 12; row++) {
        uint8_t bits = pgm_read_byte(
          &russianFont[index][row]
        );

        for (int col = 0; col < 8; col++) {
          if (bits & (0x80 >> col)) {
            screen.fillRect(
              x + col * scale,
              y + row * scale,
              scale,
              scale,
              color
            );
          }
        }
      }
    }
    else {
      if (code == 0x00F5 || code == 0x00F6) code = 'o';
      if (code == 0x00E4) code = 'a';
      if (code == 0x00FC) code = 'u';

      if (code == 0x00D5 || code == 0x00D6) code = 'O';
      if (code == 0x00C4) code = 'A';
      if (code == 0x00DC) code = 'U';

      if (code == 0x0161) code = 's';
      if (code == 0x017E) code = 'z';

      if (code == 0x2013 || code == 0x2014) {
        code = '-';
      }

      if (code == 0x2018 || code == 0x2019) {
        code = '\'';
      }

      if (
        code == 0x201C ||
        code == 0x201D ||
        code == 0x00AB ||
        code == 0x00BB
      ) {
        code = '"';
      }

      if (code < 32 || code > 126) {
        code = '?';
      }

      screen.setTextFont(1);
      screen.setTextSize(scale);
      screen.setTextColor(color);

      screen.setCursor(
        x + scale,
        y + 2 * scale
      );

      screen.write((uint8_t)code);
    }

    x += 8 * scale;
  }
}

void centeredUnicode(
  const String& s,
  int centerX,
  int y,
  int scale,
  uint16_t color
) {
  int width = characterCount(s) * 8 * scale;

  unicodeText(
    s,
    centerX - width / 2,
    y,
    scale,
    color
  );
}

//Drawing elements for the interface

uint16_t blendColor(
  uint16_t a,
  uint16_t b,
  int amount
) {
  amount = constrain(amount, 0, 255);

  int r = (
    ((a >> 11) & 31) * (255 - amount) +
    ((b >> 11) & 31) * amount
  ) / 255;

  int g = (
    ((a >> 5) & 63) * (255 - amount) +
    ((b >> 5) & 63) * amount
  ) / 255;

  int blue = (
    (a & 31) * (255 - amount) +
    (b & 31) * amount
  ) / 255;

  return (r << 11) | (g << 5) | blue;
}

void card(
  int x,
  int y,
  int w,
  int h,
  uint16_t color = panel
) {
  screen.fillRoundRect(
    x, y, w, h, 14, color
  );

  screen.drawRoundRect(
    x, y, w, h, 14, border
  );
}

void button(
  const String& label,
  int x,
  int y,
  int w,
  int h,
  uint16_t color = panel,
  uint16_t labelColor = TFT_WHITE,
  int size = 3
) {
  screen.fillRoundRect(
    x, y, w, h, 11, color
  );

  text(
    label,
    x + w / 2,
    y + h / 2,
    size,
    labelColor,
    MC_DATUM
  );
}

void field(
  int cacheIndex,
  const String& s,
  int x,
  int y,
  int w,
  int h,
  int size,
  uint16_t color,
  uint16_t backgroundColor,
  bool force
) {
  if (
    !force &&
    valueCache[cacheIndex] == s
  ) {
    return;
  }

  valueCache[cacheIndex] = s;

  TFT_eSprite area(&screen);
  area.setColorDepth(8);

  if (area.createSprite(w, h)) {
    area.fillSprite(backgroundColor);

    area.setTextFont(1);
    area.setTextSize(size);
    area.setTextColor(color);
    area.setTextDatum(MC_DATUM);

    area.drawString(
      s,
      w / 2,
      h / 2
    );

    area.pushSprite(x, y);
    area.deleteSprite();
  }
  else {
    screen.fillRect(
      x, y, w, h, backgroundColor
    );

    text(
      s,
      x + w / 2,
      y + h / 2,
      size,
      color,
      MC_DATUM
    );
  }
}

//Wi-Fi setup through the touchscreen and local pairing network
void releaseGraphics();
void drawPage();
void paintPage(bool force);
void closeOverlay();
Preferences wifiStore;
String wifiSavedSSID, wifiSavedPassword;
String wifiPendingSSID, wifiPendingPassword;
String wifiChosenSSID;
String wifiEntry;
String wifiUiMessage = "Select a network";
String sensorWifiMessage = "No reply";
bool wifiConfigPending = false;
uint32_t wifiConfigStarted = 0;
uint32_t wifiSettingsLastPaint = 0;
//Set the same private pairing password on both ESP32 boards
const char* robiPairApSsid = "Robi-Link-6C6886";
const char* robiPairPassword = "PAIR_PASSWORD";
const char* robiProvisionUrl = "http://192.168.4.1/robi/provision";
const char* robiClearUrl = "http://192.168.4.1/robi/clear";
enum RobiSyncState { ROBI_SYNC_IDLE, ROBI_SYNC_JOIN_AP };
RobiSyncState wifiSyncState = ROBI_SYNC_IDLE;
bool wifiSyncErase = false;
uint32_t wifiSyncStarted = 0;

const int VIEW_WIFI_SCAN = 7;
const int VIEW_WIFI_KEYBOARD = 8;
const int VIEW_MED_EDITOR = 9;
const int VIEW_MED_ALERT = 10;
const int WIFI_SCAN_MAX = 12;
String wifiScanNames[WIFI_SCAN_MAX];
bool wifiScanOpen[WIFI_SCAN_MAX];
int wifiScanCount = 0;
int wifiScanPage = 0;
int wifiKbStep = 0;          
void medicineAcceptName(const String& name);
void medicineOpenList();
void medicineDrawEditor();
bool wifiKbSymbols = false;
bool wifiKbShift = false;
bool wifiKbShowPass = false;
bool medicineRuKeyboard = false;
const char* medRuKeys[4][10] = {
  {"й","ц","у","к","е","н","г","ш","щ","з"},
  {"х","ъ","ф","ы","в","а","п","р","о","л"},
  {"д","ж","э","я","ч","с","м","и","т","ь"},
  {"б","ю","ё","1","2","3","4","5","6","7"}
};
void removeLastUtf8(String& value) {
  if(value.isEmpty())return;
  int i=(int)value.length()-1;
  while(i>0 && (((uint8_t)value[i]&0xC0)==0x80)) i--;
  value.remove(i);
}
void wifiStartSensorSync(bool erase) {
  if (!erase && (wifiSavedSSID.isEmpty() || wifiSavedSSID.length() > 32)) {
    wifiUiMessage = "No saved home Wi-Fi";
    return;
  }
  wifiSyncErase = erase;
  wifiSyncState = ROBI_SYNC_JOIN_AP;
  wifiSyncStarted = millis();
  sensorWifiMessage = "Pairing via Wi-Fi...";
  wifiUiMessage = "Connecting to sensor ESP32...";
  WiFi.disconnect(false, false);
  WiFi.mode(WIFI_STA);
  WiFi.begin(robiPairApSsid, robiPairPassword);
}
void wifiConnectScreen(const String& ssid, const String& pass) {
  if (ssid.isEmpty() || ssid.length() > 32 || pass.length() > 63) {
    wifiUiMessage = "SSID/password too long";
    return;
  }
  wifiSyncState = ROBI_SYNC_IDLE;
  wifiPendingSSID = ssid;
  wifiPendingPassword = pass;
  wifiConfigPending = true;
  wifiConfigStarted = millis();
  sensorWifiMessage = "Waiting for display...";
  wifiUiMessage = "Checking home Wi-Fi...";
  WiFi.disconnect(false, false);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.isEmpty() ? nullptr : pass.c_str());
}
void wifiForgetBoth() {
  wifiStore.remove("ssid");
  wifiStore.remove("pass");
  wifiSavedSSID = "";
  wifiSavedPassword = "";
  wifiConfigPending = false;
  wifiPendingSSID = "";
  wifiPendingPassword = "";
  wifiStartSensorSync(true);
}
bool wifiPostToSensor(bool erase) {
  WiFiClient transport;
  HTTPClient request;
  String url = erase ? robiClearUrl : robiProvisionUrl;
  if (!request.begin(transport, url)) return false;
  request.setConnectTimeout(2500);
  request.setTimeout(3000);
  request.addHeader("Content-Type", "application/json");
  JsonDocument data;
  data["pair"] = robiPairPassword;
  if (!erase) {
    data["ssid"] = wifiSavedSSID;
    data["pass"] = wifiSavedPassword;
  }
  String payload;
  serializeJson(data, payload);
  int status = request.POST(payload);
  request.end();
  payload = "";
  return status == 200;
}
void wifiScanNearby() {
  wifiScanCount = 0;
  wifiScanPage = 0;
  wifiUiMessage = "Scanning...";
  screen.fillScreen(bg);
  text("Searching Wi-Fi...", 20, 42, 3, white);
  int count = WiFi.scanNetworks(false, false);
  for (int i = 0; i < count && wifiScanCount < WIFI_SCAN_MAX; i++) {
    String name = WiFi.SSID(i);
    if (name.length() == 0 || name == robiPairApSsid) continue;
    bool repeated = false;
    for (int k = 0; k < wifiScanCount; k++) {
      if (wifiScanNames[k] == name) { repeated = true; break; }
    }
    if (repeated) continue;
    wifiScanNames[wifiScanCount] = name;
    wifiScanOpen[wifiScanCount] = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);
    ++wifiScanCount;
  }
  WiFi.scanDelete();
  wifiUiMessage = wifiScanCount ? "Choose a network" : "No networks found";
  viewMode = VIEW_WIFI_SCAN;
}
void drawWifiList() {
  releaseGraphics();
  screen.fillScreen(bg);
  text("Wi-Fi networks", 14, 8, 3, white);
  text(String(wifiScanCount) + " networks", 280, 18, 2, muted);
  for (int i = 0; i < 4; i++) {
    int n = wifiScanPage * 4 + i;
    if (n >= wifiScanCount) break;
    int y = 52 + i * 51;
    card(12, y, 456, 46);
    String label = wifiScanNames[n];
    if (label.length() > 23) label = label.substring(0, 23) + "...";
    text(label, 22, y + 23, 2, white, ML_DATUM);
    text(wifiScanOpen[n] ? "Open" : "Locked", 458, y + 23, 2, cyan, MR_DATUM);
  }
  button("Back", 8, 270, 110, 45);
  button("Scan", 127, 270, 110, 45);
  button("Manual", 246, 270, 110, 45);
  button("More", 365, 270, 107, 45, orange, bg, 2);
}
void wifiBeginKeyboard(int step, const String& initial) {
  wifiKbStep = step;
  wifiEntry = initial;
  wifiKbSymbols = false;
  wifiKbShift = false;
  wifiKbShowPass = false;
  viewMode = VIEW_WIFI_KEYBOARD;
}
void drawWifiKeyboard() {
  releaseGraphics();
  screen.fillScreen(bg);
  text(wifiKbStep == 0 ? "Network name" :
       wifiKbStep == 1 ? "Wi-Fi password" : "Medicine name", 12, 8, 3, white);
  button("Cancel", 360, 4, 108, 38, panel, cyan, 2);
  card(8, 45, 464, 42);
  String visible = wifiEntry;
  if (wifiKbStep == 1 && !wifiKbShowPass) {
    visible = "";
    for (size_t i = 0; i < wifiEntry.length(); ++i) visible += '*';
  }
  if (wifiKbStep==2) {
    visible=firstCharacters(visible,24);
    unicodeText(visible,18,55,2,white);
  } else {
    if (visible.length() > 27) visible = "..." + visible.substring(visible.length() - 24);
    text(visible, 18, 66, 2, white, ML_DATUM);
  }
  if (wifiKbStep == 1) text(wifiKbShowPass ? "Hide" : "Show", 457, 65, 2, cyan, MR_DATUM);

  const char* alpha[4] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
  const char* symbol[4] = {"1234567890", "!@#$%^&*()", "-_=+[]{};:", ".,/?\\|'`~"};
  for (int row = 0; row < 4; row++) {
    const char* keys = wifiKbSymbols ? symbol[row] : alpha[row];
    for (int col = 0; col < 10; col++) {
      if (!(wifiKbStep==2 && medicineRuKeyboard && !wifiKbSymbols) && keys[col] == 0) break;
      int x = 9 + col * 46;
      int y = 97 + row * 42;
      screen.fillRoundRect(x, y, 42, 38, 6, panel);
      if(wifiKbStep==2 && medicineRuKeyboard && !wifiKbSymbols) {
        unicodeText(String(medRuKeys[row][col]),x+13,y+10,2,white);
      } else {
        char buf[2] = {keys[col], 0};
        if (!wifiKbSymbols && wifiKbShift && keys[col] >= 'a' && keys[col] <= 'z')
          buf[0] = keys[col] - 32;
        text(buf, x + 21, y + 19, 2, white, MC_DATUM);
      }
    }
  }
  button(wifiKbSymbols ? "ABC" : "#+=", 7, 268, 80, 46, panel, white, 2);
  button(wifiKbStep==2 ? (medicineRuKeyboard ? "EN" : "RU") : "a/A", 94, 268, 76, 46, panel, white, 2);
  button("Space", 176, 268, 98, 46, panel, white, 2);
  button("Del", 281, 268, 84, 46, panel, white, 2);
  button("OK", 373, 268, 99, 46, orange, bg, 2);
}

String lastSettingsNetwork, lastSettingsSensor, lastSettingsMessage;
void drawSettingsPanel(bool force = false) {
  String active = WiFi.status() == WL_CONNECTED ? WiFi.SSID() : "Not connected";
  if (active.length() > 25) active = active.substring(0, 25) + "...";
  String networkLine = "Network: " + active;
  String sensorLine = "Voice ESP32: " + sensorWifiMessage;
  String infoLine = wifiUiMessage;
  if (infoLine.length() > 37) infoLine = infoLine.substring(0, 37);

  if (force) {
    screen.fillRect(0, 42, 480, 224, bg);
    text("Wi-Fi", 18, 54, 3, white);
    text("Choose a network or enter its name", 18, 84, 2, muted);
    button("Networks", 10, 190, 145, 55, panel, white, 2);
    button("Enter name", 165, 190, 145, 55, panel, white, 2);
    button("Forget", 320, 190, 150, 55, panel, white, 2);
    button("Sync", 340, 144, 128, 37, panel, cyan, 2);
    lastSettingsNetwork = "";
    lastSettingsSensor = "";
    lastSettingsMessage = "";
  }
  if (force || networkLine != lastSettingsNetwork) {
    screen.fillRect(16, 104, 447, 24, bg);
    text(networkLine, 20, 107, 2, cyan);
    lastSettingsNetwork = networkLine;
  }
  if (force || sensorLine != lastSettingsSensor) {
    screen.fillRect(16, 130, 316, 22, bg);
    text(sensorLine, 20, 131, 2, muted);
    lastSettingsSensor = sensorLine;
  }
  if (force || infoLine != lastSettingsMessage) {
    screen.fillRect(16, 160, 315, 22, bg);
    text(infoLine, 20, 163, 2, orange);
    lastSettingsMessage = infoLine;
  }
}

void wifiSettingsTick() {
  if (wifiConfigPending) {
    if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == wifiPendingSSID) {
      wifiStore.putString("ssid", wifiPendingSSID);
      wifiStore.putString("pass", wifiPendingPassword);
      wifiSavedSSID = wifiPendingSSID;
      wifiSavedPassword = wifiPendingPassword;
      wifiConfigPending = false;
      wifiPendingPassword = "";
      wifiStartSensorSync(false);
    } else if (millis() - wifiConfigStarted > 20000UL) {
      wifiConfigPending = false;
      wifiPendingPassword = "";
      wifiUiMessage = "Home Wi-Fi failed; check password";
      if (wifiSavedSSID.length())
        WiFi.begin(wifiSavedSSID.c_str(),
                   wifiSavedPassword.isEmpty() ? nullptr : wifiSavedPassword.c_str());
    }
  }
  if (wifiSyncState == ROBI_SYNC_JOIN_AP) {
    if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == robiPairApSsid) {
      wifiUiMessage = "Sending settings to sensor...";
      bool ok = wifiPostToSensor(wifiSyncErase);
      sensorWifiMessage = ok ? (wifiSyncErase ? "Clear accepted" : "Config received")
                             : "Sync failed";
      wifiUiMessage = ok ? (wifiSyncErase ? "Wi-Fi settings cleared" : "Home Wi-Fi saved; sensor updating")
                         : "Sensor sync failed: retry";
      bool erased = wifiSyncErase;
      wifiSyncState = ROBI_SYNC_IDLE;
      wifiSyncErase = false;
      WiFi.disconnect(false, erased);
      if (!erased && wifiSavedSSID.length())
        WiFi.begin(wifiSavedSSID.c_str(),
                   wifiSavedPassword.isEmpty() ? nullptr : wifiSavedPassword.c_str());
    } else if (millis() - wifiSyncStarted > 12000UL) {
      wifiSyncState = ROBI_SYNC_IDLE;
      sensorWifiMessage = "Sensor AP unreachable";
      wifiUiMessage = "Sensor sync failed: retry";
      WiFi.disconnect(false, false);
      if (wifiSavedSSID.length())
        WiFi.begin(wifiSavedSSID.c_str(),
                   wifiSavedPassword.isEmpty() ? nullptr : wifiSavedPassword.c_str());
    }
  }
  if (viewMode == 0 && currentPage == PAGE_SETTINGS &&
      millis() - wifiSettingsLastPaint >= 1200UL) {
    wifiSettingsLastPaint = millis();
    drawSettingsPanel(false); // unchanged lines are never redrawn
  }
}

void wifiHandleTap(int x, int y) {
  if (viewMode == VIEW_WIFI_SCAN) {
    if (y >= 270) {
      if (x < 120) { closeOverlay(); currentPage = PAGE_SETTINGS; drawPage(); paintPage(true); }
      else if (x < 240) { wifiScanNearby(); drawWifiList(); }
      else if (x < 360) { wifiChosenSSID = ""; wifiBeginKeyboard(0, ""); drawWifiKeyboard(); }
      else { if ((wifiScanPage + 1) * 4 < wifiScanCount) wifiScanPage++; else wifiScanPage = 0; drawWifiList(); }
      return;
    }
    if (y < 52 || y >= 252) return;
    int row = (y - 52) / 51;
    int index = wifiScanPage * 4 + row;
    if (index >= 0 && index < wifiScanCount) {
      wifiChosenSSID = wifiScanNames[index];
      if (wifiScanOpen[index]) {
        wifiConnectScreen(wifiChosenSSID, "");
        viewMode = 0; currentPage = PAGE_SETTINGS; drawPage(); paintPage(true);
      } else {
        wifiBeginKeyboard(1, ""); drawWifiKeyboard();
      }
    }
    return;
  }
  if (viewMode != VIEW_WIFI_KEYBOARD) return;
  if (y < 43 && x > 350) {
    if (wifiKbStep == 2) { viewMode = VIEW_MED_EDITOR; medicineDrawEditor(); }
    else { viewMode = 0; currentPage = PAGE_SETTINGS; drawPage(); paintPage(true); }
    return;
  }
  if (y >= 45 && y < 88 && x > 360 && wifiKbStep == 1) {
    wifiKbShowPass = !wifiKbShowPass; drawWifiKeyboard(); return;
  }
  if (y >= 268) {
    if (x < 90) wifiKbSymbols = !wifiKbSymbols;
    else if (x < 174) {
      if(wifiKbStep==2) medicineRuKeyboard=!medicineRuKeyboard;
      else wifiKbShift=!wifiKbShift;
    }
    else if (x < 276) {
      if (wifiEntry.length() < (wifiKbStep == 2 ? 64U : wifiKbStep == 1 ? 63U : 32U)) wifiEntry += ' ';
    } else if (x < 369) {
      removeLastUtf8(wifiEntry);
    } else {
      if (wifiKbStep == 0) {
        if (wifiEntry.length() == 0) return;
        wifiChosenSSID = wifiEntry;
        wifiBeginKeyboard(1, "");
      } else if (wifiKbStep == 2) {
        if (wifiEntry.length() == 0) return;
        String name = wifiEntry;
        wifiEntry = "";
        medicineAcceptName(name);
        return;
      } else {
        wifiConnectScreen(wifiChosenSSID, wifiEntry);
        wifiEntry = "";
        viewMode = 0; currentPage = PAGE_SETTINGS; drawPage(); paintPage(true);
        return;
      }
    }
    drawWifiKeyboard(); return;
  }
  if (y >= 97 && y < 262) {
    int row = (y - 97) / 42;
    int col = (x - 9) / 46;
    if (row < 0 || row > 3 || x < 9 || col < 0 || col > 9 || (x - 9) % 46 >= 42) return;
    const char* alpha[4] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
    const char* symbol[4] = {"1234567890", "!@#$%^&*()", "-_=+[]{};:", ".,/?\\|'`~"};
    if(wifiKbStep==2 && medicineRuKeyboard && !wifiKbSymbols) {
      String letter=medRuKeys[row][col];
      if(wifiEntry.length()+letter.length()<=64)wifiEntry+=letter;
    } else {
      const char* keys = wifiKbSymbols ? symbol[row] : alpha[row];
      if ((int)strlen(keys) <= col) return;
      char c = keys[col];
      if (!wifiKbSymbols && wifiKbShift && c >= 'a' && c <= 'z') c -= 32;
      if (wifiEntry.length() < (wifiKbStep == 2 ? 64U : wifiKbStep == 1 ? 63U : 32U)) wifiEntry += c;
    }
    drawWifiKeyboard();
  }
}

void wifiHandleSettingsTap(int x, int y) {
  if (y >= 144 && y < 183 && x >= 340 && wifiSyncState == ROBI_SYNC_IDLE) {
    if (wifiSavedSSID.length()) wifiStartSensorSync(false);
    else wifiUiMessage = "Connect a network first";
    drawSettingsPanel(false);
    return;
  }
  if (y >= 190 && y < 248) {
    if (x < 160) { wifiScanNearby(); drawWifiList(); }
    else if (x < 315) { wifiChosenSSID=""; wifiBeginKeyboard(0,""); drawWifiKeyboard(); }
    else { wifiForgetBoth(); drawSettingsPanel(false); }
  }
}

//Medication reminders stored in permanent memory
//Screen reminders work offline when the clock is set
const int MED_MAX = 8;
const int MED_QUEUE_MAX = 16;
const uint32_t MED_SNOOZE_SECONDS = 600;
const int MED_LIST_PER_PAGE = 3;
void medicineDrawEditor();
Medicine medicines[MED_MAX];
uint32_t medLastFire[MED_MAX][2] = {};
uint32_t medSnooze[MED_MAX][2] = {};
Preferences medicineStore;
int medCount = 0, medPage = 0, medEditIndex = -1;
Medicine medDraft = {"", 0, 0, {8, 20}, {0, 0}};
MedEvent medQueue[MED_QUEUE_MAX];
uint8_t medQHead = 0, medQCount = 0;
MedEvent medActive = {0, 0};
String sensorStationIP;
uint32_t medLastTick = 0;
uint32_t medLastMinuteKey = 0;
//Retry LED and voice notifications in the background
bool medRemotePending = false;
bool medRemoteStop = false;
uint32_t medRemoteId = 0;
uint32_t medAlertSequence = 0;
uint32_t medRemoteNextTry = 0;
uint32_t medRemoteStartedAt = 0;
uint8_t medRemoteTries = 0;
String medRemoteVoiceText;

String medKey(const char* prefix, int idx, int slot = -1) {
  String result = String(prefix) + String(idx);
  if (slot >= 0) result += String(slot);
  return result;
}
String medTime(uint8_t hour, uint8_t minute) {
  char value[8];
  snprintf(value, sizeof(value), "%02u:%02u", hour, minute);
  return String(value);
}
String medDescription(const Medicine& item) {
  if (item.frequency == 1)
    return medTime(item.hour[0],item.minute[0]) + ", " + medTime(item.hour[1],item.minute[1]);
  if (item.frequency == 2) {
    const char* days[] = {"Mon","Tue","Wed","Thu","Fri","Sat","Sun"};
    return String(days[item.weekday]) + " " + medTime(item.hour[0],item.minute[0]);
  }
  return "Daily " + medTime(item.hour[0],item.minute[0]);
}
void medicineLoad() {
  medicineStore.begin("robi_meds", false);
  medCount = min((int)medicineStore.getUChar("count",0), MED_MAX);
  for (int i=0; i<medCount; ++i) {
    JsonDocument data;
    if (deserializeJson(data, medicineStore.getString(medKey("m",i).c_str(), "{}"))) {
      medicines[i].name=""; continue;
    }
    medicines[i].name = String(data["name"] | "");
    medicines[i].frequency = constrain((int)(data["freq"] | 0),0,2);
    medicines[i].weekday = constrain((int)(data["day"] | 0),0,6);
    medicines[i].hour[0] = constrain((int)(data["h0"] | 8),0,23);
    medicines[i].hour[1] = constrain((int)(data["h1"] | 20),0,23);
    medicines[i].minute[0] = constrain((int)(data["t0"] | 0),0,59);
    medicines[i].minute[1] = constrain((int)(data["t1"] | 0),0,59);
    for(int s=0;s<2;s++) {
      medLastFire[i][s]=medicineStore.getUInt(medKey("f",i,s).c_str(),0);
      medSnooze[i][s]=medicineStore.getUInt(medKey("z",i,s).c_str(),0);
    }
  }
}
void medicineSaveIndex(int i) {
  JsonDocument data;
  data["name"] = medicines[i].name;
  data["freq"] = medicines[i].frequency;
  data["day"] = medicines[i].weekday;
  data["h0"] = medicines[i].hour[0];
  data["t0"] = medicines[i].minute[0];
  data["h1"] = medicines[i].hour[1];
  data["t1"] = medicines[i].minute[1];
  String saved;
  serializeJson(data,saved);
  medicineStore.putString(medKey("m",i).c_str(),saved);
}
void medicineSaveAll() {
  medicineStore.putUChar("count",medCount);
  for (int i=0;i<medCount;i++) {
    medicineSaveIndex(i);
    for(int s=0;s<2;s++) {
      medicineStore.putUInt(medKey("f",i,s).c_str(),medLastFire[i][s]);
      medicineStore.putUInt(medKey("z",i,s).c_str(),medSnooze[i][s]);
    }
  }
  for(int i=medCount;i<MED_MAX;i++) {
    medicineStore.remove(medKey("m",i).c_str());
    for(int s=0;s<2;s++) {
      medicineStore.remove(medKey("f",i,s).c_str());
      medicineStore.remove(medKey("z",i,s).c_str());
    }
  }
}
void medicineDrawList() {
  screen.fillRect(0,42,480,224,bg);
  button("+ Add", 352, 4, 116, 35, orange,bg,2);
  if (medCount == 0) {
    text("No medicines yet",240,114,3,muted,MC_DATUM);
    text("Press + Add to create a reminder",240,164,2,white,MC_DATUM);
  }
  for(int row=0; row<MED_LIST_PER_PAGE; row++) {
    int idx=medPage*MED_LIST_PER_PAGE+row;
    if (idx >= medCount) break;
    int y=50+row*68;
    card(12,y,456,62);
    String shown=firstCharacters(medicines[idx].name,19);
    unicodeText(shown,26,y+7,2,white);
    text(medDescription(medicines[idx]),26,y+37,2,cyan);
    text("Edit >",452,y+31,2,muted,MR_DATUM);
  }
  if (medCount>MED_LIST_PER_PAGE) {
    int pageCount=(medCount+MED_LIST_PER_PAGE-1)/MED_LIST_PER_PAGE;
    button("More " + String(medPage+1) + "/" + String(pageCount),206,4,137,35,panel,cyan,2);
  }
}
void medicineOpenList() {
  viewMode=0;
  currentPage=PAGE_MEDICINES;
  drawPage();
}
void medicineBeginEdit(int i) {
  if (i<0 && medCount>=MED_MAX) return;
  medEditIndex=i;
  medDraft = i<0 ? Medicine{"",0,0,{8,20},{0,0}} : medicines[i];
  viewMode=VIEW_MED_EDITOR;
  medicineDrawEditor();
}
void medicineDrawEditor() {
  releaseGraphics();
  screen.fillScreen(bg);
  text(medEditIndex<0 ? "Add medicine" : "Edit medicine",14,8,3,white);
  button("Name",12,45,95,41,panel,cyan,2);
  card(113,44,355,43);
  String name=firstCharacters(medDraft.name,20);
  if(name.isEmpty()) text("Tap to enter name",125,66,2,muted,ML_DATUM);
  else unicodeText(name,125,56,2,white);
  text("Repeat",15,100,2,muted);
  button("Daily",12,122,143,41,medDraft.frequency==0?orange:panel,medDraft.frequency==0?bg:white,2);
  button("2/day",168,122,143,41,medDraft.frequency==1?orange:panel,medDraft.frequency==1?bg:white,2);
  button("Weekly",324,122,144,41,medDraft.frequency==2?orange:panel,medDraft.frequency==2?bg:white,2);
  text("Time 1  " + medTime(medDraft.hour[0],medDraft.minute[0]),14,180,2,white);
  button("-H",208,167,60,37,panel,white,2);
  button("+H",274,167,60,37,panel,white,2);
  button("-5",340,167,60,37,panel,white,2);
  button("+5",406,167,60,37,panel,white,2);
  if(medDraft.frequency==1) {
    text("Time 2  " + medTime(medDraft.hour[1],medDraft.minute[1]),14,226,2,white);
    button("-H",208,211,60,37,panel,white,2);
    button("+H",274,211,60,37,panel,white,2);
    button("-5",340,211,60,37,panel,white,2);
    button("+5",406,211,60,37,panel,white,2);
  } else if(medDraft.frequency==2) {
    const char* days[]={"Monday","Tuesday","Wednesday","Thursday","Friday","Saturday","Sunday"};
    text(String("Day: ")+days[medDraft.weekday],14,226,2,white);
    button("<",344,211,58,37,panel,white,2);
    button(">",410,211,58,37,panel,white,2);
  }
  button("Cancel",10,269,138,46,panel,white,2);
  if(medEditIndex>=0) button("Delete",158,269,142,46,panel,pink,2);
  else button("Clear",158,269,142,46,panel,white,2);
  button("Save",310,269,158,46,orange,bg,2);
}
void medicineAcceptName(const String& name) {
  medDraft.name=firstCharacters(name,32);
  viewMode=VIEW_MED_EDITOR;
  medicineDrawEditor();
}
void medicineAdjustTime(int slot, int x) {
  if(x < 208) return;
  if(x < 271) medDraft.hour[slot]=(medDraft.hour[slot]+23)%24;
  else if(x < 338) medDraft.hour[slot]=(medDraft.hour[slot]+1)%24;
  else if(x < 403) medDraft.minute[slot]=(medDraft.minute[slot]+55)%60;
  else medDraft.minute[slot]=(medDraft.minute[slot]+5)%60;
}
void medicineHandleEditorTap(int x,int y) {
  if(y>=44 && y<90) {
    wifiBeginKeyboard(2,medDraft.name);
    drawWifiKeyboard();
    return;
  }
  if(y>=122 && y<163) {
    medDraft.frequency= x<160?0:x<320?1:2;
    medicineDrawEditor(); return;
  }
  if(y>=167 && y<205) {
    medicineAdjustTime(0,x);
    medicineDrawEditor(); return;
  }
  if(y>=211 && y<251) {
    if(medDraft.frequency==1) medicineAdjustTime(1,x);
    if(medDraft.frequency==2) {
      if(x>=340 && x<406) medDraft.weekday=(medDraft.weekday+6)%7;
      else if(x>=406) medDraft.weekday=(medDraft.weekday+1)%7;
    }
    medicineDrawEditor(); return;
  }
  if(y<269) return;
  if(x<151) {medicineOpenList();return;}
  if(x<305) {
    if(medEditIndex>=0) {
      for(int i=medEditIndex;i<medCount-1;i++) {
        medicines[i]=medicines[i+1];
        for(int s=0;s<2;s++) { medLastFire[i][s]=medLastFire[i+1][s]; medSnooze[i][s]=medSnooze[i+1][s]; }
      }
      medCount--;
      medPage=0;
      medQCount=0;medQHead=0;
      medicineSaveAll();
    } else medDraft.name="";
    medicineOpenList();return;
  }
  medDraft.name.trim();
  if(medDraft.name.isEmpty()) {wifiBeginKeyboard(2,"");drawWifiKeyboard();return;}
  int idx=medEditIndex;
  if(idx<0) idx=medCount++;
  medicines[idx]=medDraft;
  for(int s=0;s<2;s++) {medLastFire[idx][s]=0;medSnooze[idx][s]=0;}
  medicineSaveAll();
  medicineOpenList();
}
void medicineHandleListTap(int x,int y) {
  if(y<42 && x>=350) {medicineBeginEdit(-1);return;}
  if(y<42 && x>=206 && x<343 && medCount>MED_LIST_PER_PAGE) {
    medPage=(medPage+1)%((medCount+MED_LIST_PER_PAGE-1)/MED_LIST_PER_PAGE);
    medicineDrawList();return;
  }
  if(y>=50 && y<249) {
    int row=(y-50)/68;
    if((y-50)%68>=62) return;
    int idx=medPage*MED_LIST_PER_PAGE+row;
    if(idx<medCount) medicineBeginEdit(idx);
    return;
  }
}
//Queue simultaneous reminders
bool medicineEnqueue(int index,int slot) {
  if(medQCount>=MED_QUEUE_MAX) return false;
  medQueue[(medQHead+medQCount)%MED_QUEUE_MAX]={ (uint8_t)index,(uint8_t)slot };
  medQCount++;
  return true;
}
//Convert Cyrillic medicine names to Latin letters for speech
String medicineEnglishName(String name) {
  static const char* const ruLower[] = {
    "а","б","в","г","д","е","ё","ж","з","и","й","к","л",
    "м","н","о","п","р","с","т","у","ф","х","ц","ч","ш",
    "щ","ъ","ы","ь","э","ю","я"
  };
  static const char* const ruUpper[] = {
    "А","Б","В","Г","Д","Е","Ё","Ж","З","И","Й","К","Л",
    "М","Н","О","П","Р","С","Т","У","Ф","Х","Ц","Ч","Ш",
    "Щ","Ъ","Ы","Ь","Э","Ю","Я"
  };
  static const char* const latinLower[] = {
    "a","b","v","g","d","e","yo","zh","z","i","y","k","l",
    "m","n","o","p","r","s","t","u","f","kh","ts","ch","sh",
    "shch","","y","","e","yu","ya"
  };
  static const char* const latinUpper[] = {
    "A","B","V","G","D","E","Yo","Zh","Z","I","Y","K","L",
    "M","N","O","P","R","S","T","U","F","Kh","Ts","Ch","Sh",
    "Shch","","Y","","E","Yu","Ya"
  };
  for (size_t i = 0; i < sizeof(ruLower)/sizeof(ruLower[0]); ++i) {
    name.replace(ruUpper[i],latinUpper[i]);
    name.replace(ruLower[i],latinLower[i]);
  }
  name.replace("\n", " ");
  name.replace("\r", " ");
  return name;
}

void medicineNotifySensor(const String& text, bool stop) {
  if (!stop) {
    medRemoteId = (uint32_t)time(nullptr) + (++medAlertSequence);
    medRemoteVoiceText = text;
  }
  medRemoteStop = stop;
  medRemotePending = true;
  medRemoteTries = 0;
  medRemoteStartedAt = millis();
  medRemoteNextTry = millis();
}
//Send reminder commands over the local pairing network
enum RobiMedicineNetworkState { MED_NET_IDLE, MED_NET_JOINING_AP, MED_NET_ON_AP };
RobiMedicineNetworkState medRemoteNetState=MED_NET_IDLE;
uint32_t medRemoteJoinStarted=0;

void medicineReturnToHomeWifi() {
  WiFi.disconnect(false, false);
  WiFi.mode(WIFI_STA);
  if (!wifiSavedSSID.isEmpty()) {
    WiFi.begin(wifiSavedSSID.c_str(),
               wifiSavedPassword.isEmpty() ? nullptr : wifiSavedPassword.c_str());
  }
  medRemoteNetState=MED_NET_IDLE;
  Serial.println("MEDICINE: returned to home Wi-Fi");
}
void medicineRemoteTick() {
  if (!medRemotePending) {
    if (medRemoteNetState!=MED_NET_IDLE) medicineReturnToHomeWifi();
    return;
  }
  if (wifiSyncState!=ROBI_SYNC_IDLE || wifiConfigPending) return;
  if ((int32_t)(millis()-medRemoteNextTry)<0) return;

  if (medRemoteNetState==MED_NET_IDLE) {
    Serial.println("MEDICINE: connecting DIRECTLY to sensor AP...");
    medRemoteNetState=MED_NET_JOINING_AP;
    medRemoteJoinStarted=millis();
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_STA);
    WiFi.begin(robiPairApSsid, robiPairPassword);
    medRemoteNextTry=millis()+100;
    return;
  }
  if (WiFi.status()!=WL_CONNECTED || WiFi.SSID()!=robiPairApSsid) {
    if (millis()-medRemoteJoinStarted>=16000UL) {
      Serial.println("MEDICINE: sensor AP not reachable; alarm still visible on screen");
      medicineReturnToHomeWifi();
      medRemotePending=false;
    }
    return;
  }
  medRemoteNetState=MED_NET_ON_AP;
  WiFiClient transport;
  HTTPClient request;
  request.setConnectTimeout(2000);
  request.setTimeout(3000);
  request.setReuse(false);
  const String url=String("http://192.168.4.1")+
                   (medRemoteStop?"/robi/alert-ack":"/robi/alert");
  int status=-100;
  if (request.begin(transport,url)) {
    request.addHeader("Content-Type","application/json");
    JsonDocument body;
    body["pair"]=robiPairPassword;
    body["id"]=medRemoteId;
    if (!medRemoteStop) body["text"]=medRemoteVoiceText;
    String data;
    serializeJson(body,data);
    status=request.POST(data);
    request.end();
  }
  ++medRemoteTries;
  Serial.printf("MEDICINE: direct %s HTTP %d (attempt %u)\n",
                medRemoteStop?"ACK":"VOICE+LED",status,medRemoteTries);
  if (status==200) {
    medRemotePending=false;
    medRemoteVoiceText="";
    medicineReturnToHomeWifi();
  } else if (medRemoteTries>=5 || millis()-medRemoteStartedAt>60000UL) {
    Serial.println("MEDICINE: alert command failed; check sensor serial log");
    medRemotePending=false;
    medicineReturnToHomeWifi();
  } else {
    medRemoteNextTry=millis()+2000UL;
  }
}
void medicineDrawAlert() {
  releaseGraphics();
  viewMode=VIEW_MED_ALERT;
  screen.fillScreen(bg);
  text("MEDICINE REMINDER",240,43,3,orange,MC_DATUM);
  String name=firstCharacters(medicines[medActive.index].name,23);
  int x=max(20,240-characterCount(name)*8);
  unicodeText(name,x,93,2,white);
  text("Time: "+medTime(medicines[medActive.index].hour[medActive.slot],
                        medicines[medActive.index].minute[medActive.slot]),
       240,153,3,cyan,MC_DATUM);
  text("Follow your prescribed schedule",240,197,2,muted,MC_DATUM);
  button("Taken",10,247,218,61,green,bg,3);
  button("In 10 min",250,247,218,61,orange,bg,3);
}
void medicineFinishAlert(bool snooze) {
  if(snooze) {
    uint32_t now=(uint32_t)time(nullptr);
    if(now>1700000000U) {
      medSnooze[medActive.index][medActive.slot]=now+MED_SNOOZE_SECONDS;
      medicineStore.putUInt(medKey("z",medActive.index,medActive.slot).c_str(),now+MED_SNOOZE_SECONDS);
    }
  } else {
    medSnooze[medActive.index][medActive.slot]=0;
    medicineStore.putUInt(medKey("z",medActive.index,medActive.slot).c_str(),0);
  }
  medicineNotifySensor("",true); 
  medicineOpenList();
}
void medicineTick() {
  if(millis()-medLastTick<800) return;
  medLastTick=millis();
  uint32_t epoch=(uint32_t)time(nullptr);
  if(!clockReady || epoch<1700000000U) return;
  struct tm local={};
  time_t now=(time_t)epoch;
  localtime_r(&now,&local);
  int dayId=(local.tm_year+1900)*10000+(local.tm_mon+1)*100+local.tm_mday;
  uint32_t minuteKey=epoch/60;
  if(minuteKey!=medLastMinuteKey) {
    medLastMinuteKey=minuteKey;
    for(int i=0;i<medCount;i++) {
      if(medicines[i].name.isEmpty()) continue;
      int slots=medicines[i].frequency==1?2:1;
      bool weekdayOk=medicines[i].frequency!=2 || (local.tm_wday+6)%7==medicines[i].weekday;
      for(int s=0;s<slots;s++) {
        if(weekdayOk && local.tm_hour==medicines[i].hour[s] &&
           local.tm_min==medicines[i].minute[s] && medLastFire[i][s]!=(uint32_t)dayId) {
          medLastFire[i][s]=dayId;
          medicineStore.putUInt(medKey("f",i,s).c_str(),dayId);
          medicineEnqueue(i,s);
        }
      }
    }
  }
  for(int i=0;i<medCount;i++) for(int s=0;s<2;s++) {
    if(medSnooze[i][s] && epoch >=medSnooze[i][s]) {
      medSnooze[i][s]=0;
      medicineStore.putUInt(medKey("z",i,s).c_str(),0);
      medicineEnqueue(i,s);
    }
  }
  if(viewMode==0 && medQCount>0) {
    medActive=medQueue[medQHead];
    medQHead=(medQHead+1)%MED_QUEUE_MAX;
    medQCount--;
    medicineDrawAlert();
    medicineNotifySensor("Time to take your medicine: " + medicineEnglishName(medicines[medActive.index].name) + ".", false);
  }
}
void releaseGraphics() {
  if (animationReady) {
    animation.deleteSprite();
    animationReady = false;
  }

  if (clockDigitReady) {
    clockDigit.deleteSprite();
    clockDigitReady = false;
  }
}
bool prepareAnimation(int w, int h) {
  if (
    animationReady &&
    animationWidth == w &&
    animationHeight == h
  ) {
    return true;
  }

  if (animationReady) {
    animation.deleteSprite();
  }

  animation.setColorDepth(8);

  animationReady =
    animation.createSprite(w, h) != nullptr;

  animationWidth = w;
  animationHeight = h;

  return animationReady;
}

//Page header and navigation

void drawNavigation() {
  screen.fillRect(
    0, 267, 480, 53, bg
  );

  button(
    "Back",
    8, 270, 146, 48
  );

  button(
    "Menu",
    167, 270, 146, 48,
    orange, bg
  );

  button(
    "Next",
    326, 270, 146, 48
  );
}

void drawHeader(const String& title) {
  text(
    title,
    18, 10,
    3, white
  );

  if (lastAnswer.length()) {
    button(
      "AI",
      420, 3, 48, 36,
      panel, cyan, 2
    );
  }
  else {
    screen.fillCircle(
      450, 21, 5,
      WiFi.status() == WL_CONNECTED
        ? green
        : orange
    );
  }
}

//Main menu and icons

void menuIcon(
  int page,
  int x,
  int y,
  uint16_t color
) {
  if (page == PAGE_SETTINGS) {
    screen.drawCircle(x,y,13,color);
    screen.drawCircle(x,y,5,color);
  }
  else if (page == PAGE_CLOCK) {
    screen.drawCircle(x, y, 15, color);

    screen.drawLine(
      x, y,
      x, y - 9,
      color
    );

    screen.drawLine(
      x, y,
      x + 8, y + 4,
      color
    );
  }
  else if (page == PAGE_WEATHER) {
    screen.fillCircle(x, y, 9, color);

    for (int i = 0; i < 8; i++) {
      float a = i * PI / 4;

      screen.drawLine(
        x + cosf(a) * 13,
        y + sinf(a) * 13,
        x + cosf(a) * 18,
        y + sinf(a) * 18,
        color
      );
    }
  }
  else if (page == PAGE_ROOM) {
    screen.drawLine(
      x - 17, y,
      x, y - 15,
      color
    );

    screen.drawLine(
      x, y - 15,
      x + 17, y,
      color
    );

    screen.drawRect(
      x - 12, y,
      24, 16,
      color
    );

    screen.drawRect(
      x - 3, y + 5,
      6, 11,
      color
    );
  }
  else if (page == PAGE_HEALTH) {
    screen.fillCircle(
      x - 7, y - 5, 9, color
    );

    screen.fillCircle(
      x + 7, y - 5, 9, color
    );

    screen.fillTriangle(
      x - 15, y - 1,
      x + 15, y - 1,
      x, y + 16,
      color
    );
  }
  else if (page == PAGE_CALENDAR) {
    screen.drawRoundRect(
      x - 16, y - 14,
      32, 30, 4,
      color
    );

    screen.drawFastHLine(
      x - 15, y - 5, 30, color
    );

    for (int row = 0; row < 2; row++) {
      for (int col = 0; col < 3; col++) {
        screen.fillRect(
          x - 10 + col * 8,
          y + row * 8,
          4, 4,
          color
        );
      }
    }
  }
  else {
    screen.drawRoundRect(
      x - 13, y - 17,
      26, 34, 3,
      color
    );

    for (int row = 0; row < 3; row++) {
      screen.drawFastHLine(
        x - 7,
        y - 7 + row * 8,
        14,
        color
      );
    }
  }
}

void drawMenu() {
  viewMode = 5;
  wasTouched = false;

  releaseGraphics();
  screen.fillScreen(bg);

  text(
    "Choose a page",
    18, 10,
    3, white
  );

  const char* names[] = {
    "Clock",
    "Weather",
    "Room",
    "Health",
    "Calendar",
    "Notes",
    "Time tools",
    "Medicines",
    "Settings"
  };

  for (int i = 0; i < pageCount; i++) {
    int col = i % 2;
    int row = i / 2;

    int x = 12 + col * 234;
    int y = 42 + row * 43;

    bool selected =
      i == (int)currentPage;

    card(
      x, y, 222, 40,
      selected ? 0x2924 : panel
    );

    menuIcon(
      i,
      x + 26,
      y + 20,
      selected ? orange : cyan
    );

    text(
      names[i],
      x + 50,
      y + 20,
      2,
      white,
      ML_DATUM
    );
  }

  button(
    "Close",
    12, 270, 456, 48,
    orange, bg
  );
}

//Clock display

void drawClockDigit(int digit, int x) {
  const uint8_t masks[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66,
    0x6D, 0x7D, 0x07, 0x7F, 0x6F
  };

  uint8_t mask =
    digit >= 0 && digit <= 9
      ? masks[digit]
      : 0x40;

  if (!clockDigitReady) {
    clockDigit.setColorDepth(8);

    clockDigitReady =
      clockDigit.createSprite(92, 176) != nullptr;
  }

  if (!clockDigitReady) {
    screen.fillRect(
      x, 47, 92, 176, TFT_BLACK
    );

    text(
      digit >= 0 ? String(digit) : "-",
      x + 46, 135,
      10, white,
      MC_DATUM
    );

    return;
  }

  clockDigit.fillSprite(TFT_BLACK);

  clockDigit.fillRoundRect(
    15, 3, 60, 12, 5,
    mask & 1 ? white : TFT_BLACK
  );

  clockDigit.fillRoundRect(
    77, 18, 11, 62, 4,
    mask & 2 ? white : TFT_BLACK
  );

  clockDigit.fillRoundRect(
    77, 96, 11, 62, 4,
    mask & 4 ? white : TFT_BLACK
  );

  clockDigit.fillRoundRect(
    15, 161, 60, 12, 5,
    mask & 8 ? white : TFT_BLACK
  );

  clockDigit.fillRoundRect(
    2, 96, 11, 62, 4,
    mask & 16 ? white : TFT_BLACK
  );

  clockDigit.fillRoundRect(
    2, 18, 11, 62, 4,
    mask & 32 ? white : TFT_BLACK
  );

  clockDigit.fillRoundRect(
    15, 82, 60, 12, 5,
    mask & 64 ? white : TFT_BLACK
  );

  clockDigit.pushSprite(x, 47);
}

void paintClock(bool force) {
  String clockText = "--:--";
  String dateText = "Connecting to time service";

  if (clockReady) {
    char buffer[8];

    snprintf(
      buffer,
      sizeof(buffer),
      "%02d:%02d",
      localClock.tm_hour,
      localClock.tm_min
    );

    clockText = buffer;

    const char* weekdays[] = {
      "Sunday",
      "Monday",
      "Tuesday",
      "Wednesday",
      "Thursday",
      "Friday",
      "Saturday"
    };

    dateText =
      String(weekdays[localClock.tm_wday]) +
      ", " +
      localClock.tm_mday +
      " " +
      monthNames[localClock.tm_mon] +
      " " +
      String(localClock.tm_year + 1900);
  }

  const int positions[] = {
    30, 128, 264, 362
  };

  const int characters[] = {
    0, 1, 3, 4
  };

  for (int i = 0; i < 4; i++) {
    int p = characters[i];

    if (
      force ||
      previousClock.length() != 5 ||
      clockText[p] != previousClock[p]
    ) {
      drawClockDigit(
        clockText[p] == '-'
          ? -1
          : clockText[p] - '0',
        positions[i]
      );
    }
  }

  previousClock = clockText;

  int colonOn =
    clockReady
      ? localClock.tm_sec % 2
      : 1;

  if (
    force ||
    colonOn != previousColon
  ) {
    uint16_t color =
      colonOn ? white : TFT_BLACK;

    screen.fillCircle(
      240, 103, 6, color
    );

    screen.fillCircle(
      240, 169, 6, color
    );

    previousColon = colonOn;
  }

  if (
    force ||
    dateText != previousDate
  ) {
    screen.fillRect(
      0, 233, 480, 32,
      TFT_BLACK
    );

    centeredUnicode(
      dateText,
      240, 237,
      2, muted
    );

    previousDate = dateText;
  }
}
//Weather display and animation

int weatherKind(int code) {
  if (code == 0) return 0;
  if (code == 1 || code == 2) return 1;
  if (code == 3) return 2;
  if (code == 45 || code == 48) return 3;

  if (
    (code >= 71 && code <= 77) ||
    code == 85 ||
    code == 86
  ) {
    return 5;
  }
  if (code >= 95) return 6;
  if (
    (code >= 51 && code <= 67) ||
    (code >= 80 && code <= 82)
  ) {
    return 4;
  }
  return 2;
}

String weatherDescription(int code, int isDay) {
  if (code == 0) {
    return isDay ? "Sunny" : "Clear night";
  }

  if (code == 1) return "Mostly clear";
  if (code == 2) return "Partly cloudy";
  if (code == 3) return "Cloudy";

  if (code == 45 || code == 48) {
    return "Fog";
  }

  if (code >= 51 && code <= 57) return "Drizzle";
  if (code >= 61 && code <= 67) return "Rain";
  if (code >= 71 && code <= 77) return "Snow";
  if (code >= 80 && code <= 82) return "Rain showers";

  if (code == 85 || code == 86) {
    return "Snow showers";
  }

  if (code >= 95) return "Thunderstorm";

  return "Weather code " + String(code);
}

void spriteCloud(int x, int y) {
  animation.fillRoundRect(
    x - 63, y,
    126, 36, 18,
    0xC638
  );
  animation.fillCircle(
    x - 35, y + 5,
    25, 0xDEFB
  );
  animation.fillCircle(
    x - 2, y - 9,
    36, white
  );
  animation.fillCircle(
    x + 35, y + 3,
    27, 0xDEFB
  );
  animation.fillRoundRect(
    x - 53, y + 4,
    108, 29, 13,
    0xDEFB
  );
}
void updateWeatherAnimation(bool force) {
  if (!weather.valid) {
    return;
  }

  uint32_t now = millis();

  if (
    !force &&
    now - lastAnimationAt < 110
  ) {
    return;
  }

  lastAnimationAt = now;

  if (!prepareAnimation(200, 150)) {
    return;
  }

  for (int y = 0; y < 150; y++) {
    animation.drawFastHLine(
      0, y, 200,
      blendColor(
        weatherTop,
        weatherBottom,
        y * 255 / 150
      )
    );
  }

  int kind = weatherKind(weather.code);
  float phase = now / 1000.0f;

  if (kind == 0 || kind == 1) {
    int sx = kind == 0 ? 98 : 65;
    int sy = kind == 0 ? 65 : 46;

    if (weather.isDay) {
      for (int i = 0; i < 10; i++) {
        float angle =
          phase * 0.12f + i * PI / 5;

        int x1 =
          sx + cosf(angle) * 38;

        int y1 =
          sy + sinf(angle) * 38;

        int x2 =
          sx + cosf(angle) * 47;

        int y2 =
          sy + sinf(angle) * 47;

        animation.drawLine(
          x1, y1, x2, y2, orange
        );

        animation.drawLine(
          x1 + 1, y1,
          x2 + 1, y2,
          orange
        );
      }

      animation.fillCircle(
        sx, sy, 30, orange
      );

      animation.fillCircle(
        sx - 5, sy - 5,
        24, 0xFE8A
      );
    }
    else {
      animation.fillCircle(
        sx, sy, 31, 0xE75D
      );

      animation.fillCircle(
        sx + 15, sy - 10,
        28,
        blendColor(
          weatherTop,
          weatherBottom,
          sy * 255 / 150
        )
      );
    }
  }

  if (kind != 0) {
    int movement =
      (int)(4 * sinf(phase * 0.5f));

    spriteCloud(
      kind == 1
        ? 114 + movement
        : 100 + movement,
      62
    );
  }

  if (kind == 3) {
    for (int i = 0; i < 3; i++) {
      animation.fillRoundRect(
        32 + (int)(5 * sinf(phase + i)),
        106 + i * 12,
        135, 4, 2,
        muted
      );
    }
  }

  if (kind == 4 || kind == 6) {
    for (int i = 0; i < 7; i++) {
      int y =
        104 + ((now / 20 + i * 17) % 35);

      int x = 43 + i * 19;

      animation.drawLine(
        x, y,
        x - 4, y + 9,
        cyan
      );

      animation.drawLine(
        x + 1, y,
        x - 3, y + 9,
        cyan
      );
    }
  }

  if (kind == 5) {
    for (int i = 0; i < 7; i++) {
      int y =
        102 + ((now / 45 + i * 11) % 39);

      int x =
        35 + i * 21 +
        (int)(3 * sinf(phase + i));

      animation.drawLine(
        x - 3, y,
        x + 3, y,
        white
      );

      animation.drawLine(
        x, y - 3,
        x, y + 3,
        white
      );
    }
  }

  if (kind == 6) {
    animation.fillTriangle(
      102, 83,
      87, 112,
      108, 106,
      orange
    );

    animation.fillTriangle(
      108, 106,
      96, 135,
      123, 99,
      orange
    );
  }
  animation.pushSprite(22, 75);
}
void paintWeather(bool force) {
  field(
    0,
    weather.valid
      ? String(weather.temperature, 1) + " C"
      : "-- C",
    234, 73, 222, 67,
    5,
    white, panel,
    force
  );
  field(
    1,
    weather.valid
      ? weatherDescription(
          weather.code,
          weather.isDay
        )
      : weatherMessage,
    230, 143, 230, 30,
    2,
    muted, panel,
    force
  );

  field(
    2,
    weather.valid
      ? "Feels like " +
        String(weather.feels, 1) + " C"
      : "Waiting for weather",
    230, 178, 230, 29,
    2,
    orange, panel,
    force
  );

  field(
    3,
    weather.valid
      ? "Wind " +
        String(weather.wind, 1) + " km/h"
      : "Wind --",
    230, 214, 230, 29,
    2,
    cyan, panel,
    force
  );

  updateWeatherAnimation(force);
}

//Room temperature, humidity and light display

void paintRoom(bool force) {
  bool fresh =
    climateReceived &&
    millis() - climateAt < 10000;

  bool freshLight =
    lightReceived &&
    millis() - lightAt < 10000;

  field(
    0,
    fresh
      ? String(roomTemperature, 1) + " C"
      : "-- C",
    254, 58, 198, 48,
    3,
    orange, panel,
    force
  );

  field(
    1,
    fresh
      ? String(roomHumidity, 0) + " %"
      : "-- %",
    254, 130, 198, 48,
    3,
    cyan, panel,
    force
  );

  field(
    2,
    freshLight
      ? String(roomLight, 0) + " lux"
      : "-- lux",
    254, 202, 198, 48,
    3,
    green, panel,
    force
  );
}

//Heart rate and SpO2 display

void paintHealth(bool force) {
  bool fresh =
    healthReceived &&
    millis() - healthAt <= 4000;

  field(
    0,
    fresh && heartRate > 0
      ? String(heartRate)
      : "--",
    24, 104, 196, 74,
    6,
    pink, panel,
    force
  );

  field(
    1,
    fresh && oxygen >= 0
      ? String(oxygen)
      : "--",
    260, 104, 196, 74,
    6,
    cyan, panel,
    force
  );

  String status = "Waiting for sensor";

  if (fresh) {
    status =
      heartRate > 0 || oxygen >= 0
        ? "Measurement in progress"
        : "Place finger and wait";
  }
  field(
    2,
    status,
    20, 231, 440, 30,
    2,
    muted, bg,
    force
  );
}
//Calendar display
int daysInMonth(int year, int month) {
  const int days[] = {
    31,28,31,30,31,30,
    31,31,30,31,30,31
  };

  if (
    month == 2 &&
    (
      year % 400 == 0 ||
      (year % 4 == 0 && year % 100 != 0)
    )
  ) {
    return 29;
  }
  return days[month - 1];
}
int calendarOffset() {
  struct tm first = {};

  first.tm_year = calendarYear - 1900;
  first.tm_mon = calendarMonth - 1;
  first.tm_mday = 1;
  first.tm_hour = 12;
  first.tm_isdst = -1;

  mktime(&first);
  return (first.tm_wday + 6) % 7;
}

void drawCalendar() {
  screen.fillRect(
    0, 42, 480, 224, bg
  );
  if (!calendarInitialized) {
    text(
      "Waiting for date...",
      240, 145,
      3, muted,
      MC_DATUM
    );

    return;
  }
  button(
    "<",
    12, 43, 52, 40,
    panel, white, 3
  );
  button(
    ">",
    416, 43, 52, 40,
    panel, white, 3
  );
  text(
    String(monthNames[calendarMonth - 1]) +
      " " + calendarYear,
    240, 62,
    3, white,
    MC_DATUM
  );

  const char* weekdays[] = {
    "Mon", "Tue", "Wed", "Thu",
    "Fri", "Sat", "Sun"
  };

  for (int col = 0; col < 7; col++) {
    text(
      weekdays[col],
      48 + col * 64,
      94,
      2,
      col >= 5 ? orange : muted,
      MC_DATUM
    );
  }
  int offset = calendarOffset();
  int total =
    daysInMonth(calendarYear, calendarMonth);

  for (int day = 1; day <= total; day++) {
    int position =
      offset + day - 1;

    int col = position % 7;
    int row = position / 7;

    int x = 48 + col * 64;
    int y = 115 + row * 25;

    bool today =
      clockReady &&
      calendarYear == localClock.tm_year + 1900 &&
      calendarMonth == localClock.tm_mon + 1 &&
      day == localClock.tm_mday;

    if (today) {
      screen.fillRoundRect(
        x - 25, y - 12,
        50, 24, 7,
        orange
      );
    }
    else if (day == selectedDay) {
      screen.drawRoundRect(
        x - 25, y - 12,
        50, 24, 7,
        cyan
      );
    }
    text(
      String(day),
      x, y,
      2,
      today
        ? bg
        : (col >= 5 ? orange : white),
      MC_DATUM
    );
  }
}

void changeMonth(int direction) {
  calendarMonth += direction;

  if (calendarMonth < 1) {
    calendarMonth = 12;
    calendarYear--;
  }

  if (calendarMonth > 12) {
    calendarMonth = 1;
    calendarYear++;
  }

  calendarYear =
    constrain(calendarYear, 2000, 2099);

  selectedDay = 0;

  drawCalendar();
}

//Saving, loading and deleting notes

String noteKey(int index) {
  return "n" + String(index);
}
void loadNotes() {
  noteStorageReady =
    noteStorage.begin("robi_notes", false);

  if (!noteStorageReady) {
    Serial.println(
      "Cannot open note storage"
    );
    return;
  }
  for (int i = 0; i < maxNotes; i++) {
    String saved =
      noteStorage.getString(
        noteKey(i).c_str(),
        ""
      );

    if (!saved.length()) {
      continue;
    }

    JsonDocument json;

    if (!deserializeJson(json, saved)) {
      notes[i].text =
        json["text"] | "";

      notes[i].date =
        json["date"] | "";
    }
  }
}

int countNotes() {
  int count = 0;

  for (int i = 0; i < maxNotes; i++) {
    if (notes[i].text.length()) {
      count++;
    }
  }
  return count;
}
int noteAtPosition(int position) {
  int count = 0;
  for (int i = 0; i < maxNotes; i++) {
    if (!notes[i].text.length()) {
      continue;
    }
    if (count == position) {
      return i;
    }

    count++;
  }
  return -1;
}

bool saveNote(const String& content) {
  if (!noteStorageReady) {
    readerMessage = "Storage unavailable";
    return false;
  }
  if (!content.length()) {
    readerMessage = "Nothing to save";
    return false;
  }
  if (content.length() > maxNoteBytes) {
    readerMessage = "Note is too long";
    return false;
  }
  int slot = -1;
  for (int i = 0; i < maxNotes; i++) {
    if (!notes[i].text.length()) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    readerMessage = "Notes are full";
    return false;
  }
  String date = "Date unavailable";

  if (clockReady) {
    char buffer[32];

    strftime(
      buffer,
      sizeof(buffer),
      "%d.%m.%Y %H:%M",
      &localClock
    );

    date = buffer;
  }
  JsonDocument json;

  json["text"] = content;
  json["date"] = date;

  String saved;
  serializeJson(json, saved);

  if (
    noteStorage.putString(
      noteKey(slot).c_str(),
      saved
    ) == 0
  ) {
    readerMessage = "Could not save";
    return false;
  }

  notes[slot].text = content;
  notes[slot].date = date;
  readerMessage = "";

  Serial.println("Note saved");

  return true;
}

bool deleteNote(int slot) {
  if (
    !noteStorageReady ||
    slot < 0 ||
    slot >= maxNotes
  ) {
    return false;
  }
  if (
    !noteStorage.remove(
      noteKey(slot).c_str()
    )
  ) {
    return false;
  }
  notes[slot].text = "";
  notes[slot].date = "";

  return true;
}
//Notes page
void drawNotes() {
  screen.fillRect(
    0, 42, 480, 224, bg
  );
  int total = countNotes();

  if (!total) {
    card(
      12, 57, 456, 192
    );

    text(
      "No notes yet",
      240, 108,
      3, white,
      MC_DATUM
    );

    text(
      "Save a Robi answer",
      240, 155,
      2, muted,
      MC_DATUM
    );

    text(
      "to keep it here",
      240, 184,
      2, muted,
      MC_DATUM
    );
    return;
  }

  int pages =
    (total + notesPerPage - 1) /
    notesPerPage;

  noteListPage = constrain(
    noteListPage,
    0,
    pages - 1
  );

  text(
    String(noteListPage + 1) +
      "/" + pages,
    275, 20,
    2, muted,
    MC_DATUM
  );

  if (pages > 1) {
    button(
      "More",
      310, 3, 98, 36,
      panel, cyan, 2
    );
  }
  else {
    screen.fillRect(
      310, 3, 98, 36, bg
    );
  }

  for (int row = 0; row < notesPerPage; row++) {
    int slot = noteAtPosition(
      noteListPage * notesPerPage + row
    );

    if (slot < 0) {
      break;
    }

    int y = 48 + row * 72;

    card(
      12, y, 456, 64
    );
    unicodeText(
      firstCharacters(
        notes[slot].text,
        21
      ),
      26, y + 5,
      2, white
    );

    text(
      notes[slot].date,
      28, y + 43,
      2, muted
    );

    text(
      ">",
      444, y + 32,
      3, orange,
      MC_DATUM
    );
  }
}

//Reader for AI answers and notes

void buildReader(const String& original) {
  for (int i = 0; i < maxTextLines; i++) {
    readerLines[i] = "";
  }
  String content = original;
  content.replace("\r", " ");
  content.replace("\n", " ");
  content.replace("\t", " ");
  content.trim();

  if (!content.length()) {
    content = "No text available.";
  }

  readerLineCount = 0;
  readerPage = 0;

  int start = 0;
  int length = content.length();

  while (
    start < length &&
    readerLineCount < maxTextLines
  ) {
    while (
      start < length &&
      content[start] == ' '
    ) {
      start++;
    }

    if (start >= length) {
      break;
    }

    int p = start;
    int count = 0;
    int lastSpace = -1;

    while (
      p < length &&
      count < textColumns
    ) {
      int before = p;

      uint32_t code =
        nextCharacter(content, p);

      if (code == ' ') {
        lastSpace = before;
      }

      count++;
    }

    int end = p;

    if (
      p < length &&
      content[p] != ' ' &&
      lastSpace > start
    ) {
      end = lastSpace;
    }

    String line =
      content.substring(start, end);

    line.trim();

    readerLines[readerLineCount++] = line;
    start = end;
  }

  if (!readerLineCount) {
    readerLines[0] =
      "No text available.";

    readerLineCount = 1;
  }
  readerPageCount =
    (readerLineCount + textRows - 1) /
    textRows;
}

void drawReader() {
  viewMode = 3;
  wasTouched = false;

  releaseGraphics();
  screen.fillScreen(bg);

  text(
    readerMessage.length()
      ? readerMessage
      : (
          readerKind == 1
            ? "Robi's answer"
            : "Note"
        ),
    18, 12,
    2,
    readerMessage.length()
      ? orange
      : white
  );

  text(
    String(readerPage + 1) +
      "/" + readerPageCount,
    462, 12,
    2, muted,
    TR_DATUM
  );

  card(
    12, 43, 456, 215
  );

  int first =
    readerPage * textRows;

  for (int i = 0; i < textRows; i++) {
    int index = first + i;

    if (index >= readerLineCount) {
      break;
    }

    unicodeText(
      readerLines[index],
      28,
      51 + i * 28,
      2,
      white
    );
  }
  button(
    "<",
    8, 270, 54, 48,
    panel, white, 3
  );
  button(
    "Close",
    70, 270, 126, 48,
    panel, white, 2
  );
  button(
    readerKind == 1
      ? (answerSaved ? "Saved" : "Save")
      : "Delete",
    204, 270, 204, 48,
    orange, bg, 3
  );
  button(
    ">",
    416, 270, 56, 48,
    panel, white, 3
  );
}
void openAnswer() {
  if (!lastAnswer.length()) {
    return;
  }
  readerKind = 1;
  openedNote = -1;
  readerMessage = "";

  buildReader(lastAnswer);
  drawReader();
}
void openNote(int slot) {
  if (
    slot < 0 ||
    slot >= maxNotes
  ) {
    return;
  }
  readerKind = 2;
  openedNote = slot;
  readerMessage = "";
  buildReader(notes[slot].text);
  drawReader();
}

void changeReaderPage(int direction) {
  int page = constrain(
    readerPage + direction,
    0,
    readerPageCount - 1
  );

  if (page != readerPage) {
    readerPage = page;
    drawReader();
  }
}
void drawDeleteConfirmation() {
  viewMode = 4;
  wasTouched = false;
  screen.fillScreen(bg);
  text(
    "Delete this note?",
    240, 100,
    3, white,
    MC_DATUM
  );

  button(
    "Cancel",
    24, 180, 204, 64,
    panel, white, 3
  );

  button(
    "Delete",
    252, 180, 204, 64,
    orange, bg, 3
  );
}

//Listening and thinking animations

void startVoice(int mode) {
  bool changed = viewMode != mode;
  viewMode = mode;
  voiceStartedAt = millis();
  wasTouched = false;
  if (!changed) return;
  releaseGraphics();
  screen.fillScreen(TFT_BLACK);
  text(mode == 1 ? "Listening..." : "Thinking...",
       240, 274, 3, TFT_WHITE, MC_DATUM);
  prepareAnimation(360, 158);
  lastAnimationAt = millis() - 50;
}
void updateEyes() {
  if (viewMode != 1 && viewMode != 2) return;
  uint32_t now = millis();
  uint32_t timeout = viewMode == 1 ? 20000UL : 90000UL;
  if (now - voiceStartedAt >= timeout) {
    closeOverlay();
    return;
  }
  if (now - lastAnimationAt < 50) return;
  lastAnimationAt = now;
  if (!animationReady && !prepareAnimation(360, 158)) return;
  uint32_t elapsed = now - voiceStartedAt;
  uint32_t phase = elapsed % 5200UL;
  float openness = 1.0f;
  if (phase >= 4400 && phase < 4490)
    openness = 1.0f - (phase - 4400) / 90.0f;
  else if (phase >= 4490 && phase < 4530)
    openness = 0.0f;
  else if (phase >= 4530 && phase < 4650)
    openness = (phase - 4530) / 120.0f;
  int eyeHeight = 10 + (int)(136 * openness);
  int top = 79 - eyeHeight / 2;
  int radius = min(42, eyeHeight / 2);
  int lookX = (int)(2 * sinf(elapsed / 1400.0f));
  int lookY = (int)(2 * sinf(elapsed / 1800.0f));
  uint16_t pupilColor = screen.color565(0, 18, 23);
  animation.fillSprite(TFT_BLACK);
  for (int eye = 0; eye < 2; eye++) {
    int left = eye == 0 ? 76 : 200;
    animation.fillRoundRect(left, top, 84, eyeHeight,
                            radius, TFT_WHITE);
    if (openness > 0.7f)
      animation.fillCircle(left + 22 + lookX,
                           95 + lookY, 20, pupilColor);
  }
  animation.pushSprite(60, 65);
}

void closeOverlay() {
  viewMode = 0;
  receivingAnswer = false;
  wasTouched = false;

  releaseGraphics();

  drawPage();
  paintPage(true);
}

//Page layout and updates

void drawPage() {
  releaseGraphics();

  for (int i = 0; i < 10; i++) {
    valueCache[i] = "";
  }
  previousClock = "";
  previousDate = "";
  previousColon = -1;

  screen.fillScreen(
    currentPage == PAGE_CLOCK
      ? TFT_BLACK
      : bg
  );

  if (currentPage == PAGE_CLOCK) {
    if (lastAnswer.length()) {
      button(
        "AI",
        420, 3, 48, 36,
        panel, cyan, 2
      );
    }
  }
  else if (currentPage == PAGE_SETTINGS) {
    drawHeader("Settings");
    drawSettingsPanel(true);
  }
  else if (currentPage == PAGE_MEDICINES) {
    drawHeader("Medicines");
    medicineDrawList();
  }
  else if (currentPage == PAGE_WEATHER) {
    drawHeader("Weather");

    text(
      "Tallinn",
      22, 48,
      2, muted
    );

    card(
      12, 70, 210, 188,
      weatherBottom
    );

    card(
      224, 70, 244, 188
    );
  }
  else if (currentPage == PAGE_ROOM) {
    drawHeader("Room");

    const char* labels[] = {
      "Temperature",
      "Humidity",
      "Light"
    };

    uint16_t colours[] = {
      orange, cyan, green
    };

    for (int i = 0; i < 3; i++) {
      int y = 48 + i * 72;

      card(
        12, y, 456, 64
      );

      screen.fillRoundRect(
        18, y + 12,
        5, 40, 2,
        colours[i]
      );

      text(
        labels[i],
        34, y + 32,
        3, white,
        ML_DATUM
      );
    }
  }
  else if (currentPage == PAGE_HEALTH) {
    drawHeader("Health");

    card(
      12, 52, 222, 170
    );

    card(
      246, 52, 222, 170
    );

    text(
      "Heart rate",
      123, 79,
      2, white,
      MC_DATUM
    );

    text(
      "Blood oxygen",
      357, 79,
      2, white,
      MC_DATUM
    );

    text(
      "beats/min",
      123, 202,
      2, muted,
      MC_DATUM
    );

    text(
      "SpO2 %",
      357, 202,
      2, muted,
      MC_DATUM
    );
  }
  else if (currentPage == PAGE_CALENDAR) {
    drawHeader("Calendar");

    button(
      "Today",
      310, 3, 98, 36,
      panel, orange, 2
    );

    drawCalendar();
  }
  else if (currentPage == PAGE_TOOLS) { drawTools(); }
  else {
    drawHeader("Notes");
    drawNotes();
  }

  drawNavigation();

  lastPaintAt = 0;
  lastAnimationAt = 0;
}

void paintPage(bool force) {
  if (viewMode != 0) {
    return;
  }

  if (currentPage == PAGE_TOOLS) { paintTools(force); return; }
  if (currentPage == PAGE_SETTINGS) { return; } // updated by wifiSettingsTick()
  if (currentPage == PAGE_CLOCK) {
    paintClock(force);
    return;
  }

  if (currentPage == PAGE_WEATHER) {
    if (
      force ||
      millis() - lastPaintAt >= 1000
    ) {
      lastPaintAt = millis();
      paintWeather(force);
    }
    else {
      updateWeatherAnimation(false);
    }

    return;
  }

  if (
    !force &&
    millis() - lastPaintAt < 500
  ) {
    return;
  }

  lastPaintAt = millis();

  if (currentPage == PAGE_ROOM) {
    paintRoom(force);
  }

  if (currentPage == PAGE_HEALTH) {
    paintHealth(force);
  }
}

//Clock updates

void updateClock() {
  if (
    millis() - lastClockAt < 500
  ) {
    return;
  }
  lastClockAt = millis();
  struct tm current = {};

  if (!getLocalTime(&current, 5)) {
    return;
  }

  if (
    current.tm_year + 1900 < 2024
  ) {
    return;
  }
  bool changed =
    !clockReady ||
    current.tm_yday != localClock.tm_yday ||
    current.tm_year != localClock.tm_year;

  localClock = current;
  clockReady = true;

  if (!calendarInitialized) {
    calendarYear =
      current.tm_year + 1900;

    calendarMonth =
      current.tm_mon + 1;

    calendarInitialized = true;
  }
  if (
    changed &&
    viewMode == 0 &&
    currentPage == PAGE_CALENDAR
  ) {
    drawCalendar();
  }
}

//Weather requests in the background
void weatherTask(void* parameter) {
  for (;;) {
    uint8_t job;

    if (
      xQueueReceive(
        weatherJobs,
        &job,
        portMAX_DELAY
      ) != pdTRUE
    ) {
      continue;
    }
    WeatherResult result = {
      false, 0,
      NAN, NAN, NAN, NAN,
      -1, 1
    };

    if (
      WiFi.status() == WL_CONNECTED
    ) {
      WiFiClientSecure connection;

      //Prototype only - server certificate verification is disabled
      connection.setInsecure();
      connection.setHandshakeTimeout(15);

      HTTPClient http;

      http.setConnectTimeout(5000);
      http.setTimeout(10000);

      if (
        http.begin(
          connection,
          weatherUrl
        )
      ) {
        result.status = http.GET();

        if (result.status == 200) {
          String response =
            http.getString();

          JsonDocument json;

          if (
            !deserializeJson(
              json,
              response
            )
          ) {
            JsonObject current =
              json["current"];

            if (
              !current.isNull() &&
              !current["temperature_2m"].isNull() &&
              !current["apparent_temperature"].isNull() &&
              !current["relative_humidity_2m"].isNull() &&
              !current["wind_speed_10m"].isNull() &&
              !current["weather_code"].isNull()
            ) {
              result.temperature =
                current["temperature_2m"].as<float>();

              result.feels =
                current["apparent_temperature"].as<float>();

              result.humidity =
                current["relative_humidity_2m"].as<float>();

              result.wind =
                current["wind_speed_10m"].as<float>();

              result.code =
                current["weather_code"].as<int>();

              result.isDay =
                current["is_day"] | 1;

              result.valid =
                isfinite(result.temperature) &&
                isfinite(result.feels) &&
                isfinite(result.humidity) &&
                isfinite(result.wind);
            }
          }
        }

        http.end();
      }
    }

    xQueueOverwrite(
      weatherResults,
      &result
    );
  }
}

void updateNetwork() {
  static bool previouslyConnected = false;

  bool connected =
    WiFi.status() == WL_CONNECTED;

  if (
    connected != previouslyConnected
  ) {
    previouslyConnected = connected;

    if (connected) {
      Serial.print("WiFi connected: ");
      Serial.println(WiFi.localIP());
    }
    else {
      Serial.println(
        "WiFi disconnected"
      );
    }

    if (
      viewMode == 0 &&
      currentPage != PAGE_CLOCK &&
      !lastAnswer.length()
    ) {
      screen.fillCircle(
        450, 21, 5,
        connected ? green : orange
      );
    }
  }
  WeatherResult result;
  if (
    weatherResults &&
    xQueueReceive(
      weatherResults,
      &result,
      0
    ) == pdTRUE
  ) {
    weatherBusy = false;

    lastWeatherRequestSucceeded =
      result.valid;

    if (result.valid) {
      weather = result;
      weatherMessage = "OK";

      Serial.println(
        "Weather updated"
      );
    }
    else {
      weatherMessage =
        "Weather unavailable";

      Serial.printf(
        "Weather error: %d\n",
        result.status
      );
    }
    if (
      viewMode == 0 &&
      currentPage == PAGE_WEATHER
    ) {
      paintWeather(true);
    }
  }
  if (!connected) {
    if (!weather.valid) {
      weatherMessage = "No WiFi";
    }

    if (!medRemotePending && medRemoteNetState==MED_NET_IDLE &&
      wifiSyncState==ROBI_SYNC_IDLE &&
      millis() - lastWifiRetryAt >= 15000
    ) {
      lastWifiRetryAt = millis();
      WiFi.reconnect();
    }
    return;
  }
  if (
    !weatherJobs ||
    weatherBusy ||
    viewMode != 0
  ) {
    return;
  }
  uint32_t interval =
    lastWeatherRequestSucceeded
      ? 900000UL
      : 60000UL;

  if (
    !weatherRequested ||
    millis() - lastWeatherRequestAt >= interval
  ) {
    uint8_t job = 1;

    if (
      xQueueSend(
        weatherJobs,
        &job,
        0
      ) == pdTRUE
    ) {
      weatherBusy = true;
      weatherRequested = true;

      lastWeatherRequestAt =
        millis();
    }
  }
}

//UART messages from the sensor ESP32
//Use DS3231 time if NTP time is not available
void robiAcceptRtcEpoch(const String& line) {
  const char* number = line.c_str() + 10; 
  if (*number == '\0') return;
  char* end = nullptr;
  const unsigned long epoch = strtoul(number, &end, 10);
  if (*end != '\0' || epoch < 1700000000UL || epoch > 4102444799UL) return;
  //Keep NTP time when it is already available
  if (time(nullptr) < (time_t)1700000000) {
    struct timeval tv = { (time_t)epoch, 0 };
    if (settimeofday(&tv, nullptr) == 0) {
      Serial.printf("Display time restored from DS3231 UTC: %lu\n", epoch);
    }
  }
}
void parseLine(String line) {
  if (line.startsWith("RTC;EPOCH;")) {
    robiAcceptRtcEpoch(line);
    return;
  }
  if (line.startsWith("WIFI;SENSOR;IP;")) {
    String address = line.substring(15); address.trim();
    IPAddress parsed;
    if (parsed.fromString(address)) sensorStationIP=address;
    return;
  }
  if (line.startsWith("WIFI;SENSOR;")) {
    String state = line.substring(12);
    if (state == "RECEIVED") sensorWifiMessage = "Applying...";
    else if (state == "SAVED") sensorWifiMessage = "Connected + saved";
    else if (state == "UP") sensorWifiMessage = "Online";
    else if (state == "DOWN") sensorWifiMessage = "Offline";
    else if (state == "FAIL") sensorWifiMessage = "Connection failed";
    else if (state == "CLEARED") sensorWifiMessage = "Forgotten";
    return;
  }
  if (line == "AI;BEGIN") {
    incomingAnswer = "";
    receivingAnswer = true;
    answerOverflow = false;

    lastAnswerPartAt = millis();
    startVoice(2);
    return;
  }

  if (
    line.startsWith("AI;PART;")
  ) {
    if (receivingAnswer) {
      String part =
        line.substring(8);

      if (
        !answerOverflow &&
        incomingAnswer.length() + part.length() <= maxAnswerBytes
      ) {
        incomingAnswer += part;
      }
      else {
        answerOverflow = true;
      }

      lastAnswerPartAt = millis();
      voiceStartedAt = millis();
    }

    return;
  }

  if (line == "AI;END") {
    if (receivingAnswer) {
      receivingAnswer = false;

      if (answerOverflow) {
        incomingAnswer += " ...";
      }
      lastAnswer = incomingAnswer;
      answerSaved = false;
      openAnswer();
    }
    return;
  }

  line.trim();

  if (line == "WAKE;1") {
    incomingAnswer = "";
    receivingAnswer = false;

    startVoice(1);
    return;
  }
  if (
    line == "VOICE;PROCESSING"
  ) {
    startVoice(2);
    return;
  }

  if (line == "VOICE;DONE") {
    if (
      viewMode == 1 ||
      viewMode == 2
    ) {
      closeOverlay();
    }
    return;
  }
  if (
    line.startsWith("CLIMATE;")
  ) {
    float t;
    float h;

    if (
      sscanf(
        line.c_str(),
        "CLIMATE;%f;%f",
        &t,
        &h
      ) == 2 &&
      isfinite(t) &&
      isfinite(h)
    ) {
      roomTemperature = t;
      roomHumidity = h;

      climateReceived = true;
      climateAt = millis();
    }
  }
  else if (
    line.startsWith("LIGHT;")
  ) {
    float value = NAN;

    if (
      sscanf(
        line.c_str(),
        "LIGHT;%f",
        &value
      ) == 1 &&
      isfinite(value) &&
      value >= 0
    ) {
      roomLight = value;

      lightReceived = true;
      lightAt = millis();
    }
  }
  else if (
    line.startsWith("HEALTH;")
  ) {
    int bpm;
    int spo2;

    if (
      sscanf(
        line.c_str(),
        "HEALTH;%d;%d",
        &bpm,
        &spo2
      ) == 2
    ) {
      heartRate = bpm;
      oxygen = spo2;

      healthReceived = true;
      healthAt = millis();
    }
  }
  else if (
    line.startsWith("NOTE;ADD;")
  ) {
    bool saved =
      saveNote(line.substring(9));

    Serial.println(
      saved
        ? "NOTE SAVED"
        : readerMessage
    );

    if (
      saved &&
      viewMode == 0 &&
      currentPage == PAGE_NOTES
    ) {
      drawNotes();
    }
  }
}

void readPort(
  Stream& port,
  String& buffer,
  bool& overflow
) {
  while (port.available()) {
    char c =
      (char)port.read();

    if (c == '\n') {
      if (
        !overflow &&
        buffer.length()
      ) {
        parseLine(buffer);
      }

      buffer = "";
      overflow = false;
    }
    else if (
      c != '\r' &&
      !overflow
    ) {
      if (
        buffer.length() < 512
      ) {
        buffer += c;
      }
      else {
        buffer = "";
        overflow = true;

        Serial.println(
          "UART line too long"
        );
      }
    }
  }
}

//Page navigation and button actions

void changeMainPage(int direction) {
  currentPage = (Page)(
    (
      (int)currentPage +
      direction +
      pageCount
    ) % pageCount
  );

  drawPage();
  paintPage(true);
}
void handleTap(int x, int y) {
  if (viewMode == VIEW_WIFI_SCAN || viewMode == VIEW_WIFI_KEYBOARD) {
    wifiHandleTap(x,y);
    return;
  }
  if (viewMode == VIEW_MED_EDITOR) { medicineHandleEditorTap(x,y); return; }
  if (viewMode == VIEW_MED_ALERT) {
    if(y>=245) medicineFinishAlert(x>=240);
    return;
  }
  if (viewMode == 6) {
    if (y >= 200 && y <= 260) {
      currentPage=PAGE_TOOLS;
      closeOverlay();
    }
    return;
  }
  if (viewMode == 5) {
    if (y >= 270) {
      currentPage = PAGE_CLOCK;
      closeOverlay();
      return;
    }
    for (int i = 0; i < pageCount; i++) {
      int tileX =
        12 + (i % 2) * 234;

      int tileY =
        42 + (i / 2) * 43;

      if (
        x >= tileX &&
        x < tileX + 222 &&
        y >= tileY &&
        y < tileY + 40
      ) {
        currentPage = (Page)i;

        closeOverlay();
        return;
      }
    }
    return;
  }
  if (viewMode == 4) {
    if (
      y >= 180 &&
      y <= 244
    ) {
      if (x < 240) {
        drawReader();
      }
      else if (
        deleteNote(openedNote)
      ) {
        currentPage = PAGE_NOTES;
        noteListPage = 0;

        closeOverlay();
      }
      else {
        readerMessage =
          "Could not delete";

        drawReader();
      }
    }

    return;
  }

  if (viewMode == 3) {
    if (y < 270) {
      return;
    }

    if (x < 66) {
      changeReaderPage(-1);
    }
    else if (x < 200) {
      if (readerKind == 2) {
        currentPage = PAGE_NOTES;
      }

      closeOverlay();
    }
    else if (x < 412) {
      if (readerKind == 1) {
        if (!answerSaved) {
          answerSaved =
            saveNote(lastAnswer);

          drawReader();
        }
      }
      else {
        drawDeleteConfirmation();
      }
    }
    else {
      changeReaderPage(1);
    }

    return;
  }

  if (viewMode != 0) {
    return;
  }

  if (y >= 267) {
    if (x < 160) {
      changeMainPage(-1);
    }
    else if (x < 320) {
      drawMenu();
    }
    else {
      changeMainPage(1);
    }

    return;
  }

  if (currentPage == PAGE_MEDICINES && y < 42) {
    medicineHandleListTap(x, y); 
    return;
  }
  if (
    x >= 420 &&
    y < 42 &&
    lastAnswer.length()
  ) {
    openAnswer();
    return;
  }

  if (currentPage == PAGE_TOOLS) { tapTools(x,y); return; }
  if (currentPage == PAGE_SETTINGS) { wifiHandleSettingsTap(x,y); return; }
  if (currentPage == PAGE_MEDICINES) { medicineHandleListTap(x,y); return; }
  if (
    currentPage == PAGE_CALENDAR &&
    calendarInitialized
  ) {
    if (
      y < 42 &&
      x >= 310 &&
      x < 410 &&
      clockReady
    ) {
      calendarYear =
        localClock.tm_year + 1900;

      calendarMonth =
        localClock.tm_mon + 1;

      selectedDay = 0;

      drawCalendar();
      return;
    }

    if (
      y >= 43 &&
      y <= 83
    ) {
      if (x < 75) {
        changeMonth(-1);
      }
      else if (x > 405) {
        changeMonth(1);
      }

      return;
    }

    if (
      y >= 103 &&
      y < 253 &&
      x >= 16 &&
      x < 464
    ) {
      int col =
        (x - 16) / 64;

      int row =
        (y - 103) / 25;

      int day =
        row * 7 +
        col -
        calendarOffset() +
        1;

      if (
        day >= 1 &&
        day <= daysInMonth(
          calendarYear,
          calendarMonth
        )
      ) {
        selectedDay = day;
        drawCalendar();
      }
    }
  }
  else if (
    currentPage == PAGE_NOTES
  ) {
    if (
      y < 42 &&
      x >= 310 &&
      x < 410
    ) {
      int pages = max(
        1,
        (
          countNotes() +
          notesPerPage -
          1
        ) / notesPerPage
      );

      noteListPage =
        (noteListPage + 1) % pages;

      drawNotes();
      return;
    }

    for (int row = 0; row < notesPerPage; row++) {
      int noteY =
        48 + row * 72;

      if (
        y >= noteY &&
        y < noteY + 64
      ) {
        int slot =
          noteAtPosition(
            noteListPage * notesPerPage +
            row
          );

        if (slot >= 0) {
          openNote(slot);
        }

        return;
      }
    }
  }
}

void handleSwipe(int direction) {
  if (viewMode == 3) {
    changeReaderPage(direction);
  }
  else if (viewMode == 0) {
    changeMainPage(direction);
  }
}
//Touch handling and gesture detection
void updateTouch() {
  static bool gestureActive = false;
  static bool ignoredContact = false;
  static uint32_t releasedAt = 0;
  static uint32_t lastActionAt = 0;
  static int gestureViewMode = 0;
  static int gesturePage = 0;
  const uint32_t releaseDelay = 100;
  const uint32_t actionDelay = 350;
  touch.read();

  uint32_t now = millis();
  bool pressed =
    touch.isTouched &&
    touch.touches > 0;
  if (pressed) {
    releasedAt = 0;

    if (ignoredContact) {
      return;
    }

    int x = constrain(
      (int)touch.points[0].y,
      0,
      479
    );

    int y = constrain(
      319 - (int)touch.points[0].x,
      0,
      319
    );

    if (!gestureActive) {
      if (
        lastActionAt != 0 &&
        now - lastActionAt < actionDelay
      ) {
        ignoredContact = true;
        return;
      }

      gestureActive = true;
      wasTouched = true;

      startX = x;
      startY = y;

      gestureViewMode = viewMode;
      gesturePage = (int)currentPage;
    }

    endX = x;
    endY = y;

    return;
  }

  if (ignoredContact) {
    if (releasedAt == 0) {
      releasedAt = now;
      return;
    }

    if (now - releasedAt >= releaseDelay) {
      ignoredContact = false;
      releasedAt = 0;
      wasTouched = false;
    }

    return;
  }

  if (!gestureActive) {
    return;
  }

  if (releasedAt == 0) {
    releasedAt = now;
    return;
  }

  if (now - releasedAt < releaseDelay) {
    return;
  }

  //Complete the gesture before opening a page or action
  gestureActive = false;
  wasTouched = false;
  releasedAt = 0;

  if (
    gestureViewMode != viewMode ||
    gesturePage != (int)currentPage
  ) {
    lastActionAt = now;
    return;
  }

  int dx = endX - startX;
  int dy = endY - startY;

  bool tap =
    abs(dx) < 30 &&
    abs(dy) < 30;

  bool swipe =
    abs(dx) > 75 &&
    abs(dx) > abs(dy) * 2;

  if (tap || swipe) {
    lastActionAt = now;
  }

  if (tap) {
    handleTap(endX, endY);
  }
  else if (swipe) {
    handleSwipe(dx < 0 ? 1 : -1);
  }
}
//Timer and stopwatch

String timeToolsString(uint64_t ms,bool watch) {
  uint64_t sec=watch ? ms/1000 : (ms+999)/1000;
  char b[32];
  snprintf(b,sizeof(b),"%02lu:%02lu:%02lu",
    (unsigned long)(sec/3600),
    (unsigned long)((sec/60)%60),
    (unsigned long)(sec%60));
  return String(b);
}
void paintTools(bool force) {
  String v=timeToolsString(stopwatchMode?watchMs:timerMs,stopwatchMode);
  if(force || v!=toolsCache) {
    toolsCache=v;
    screen.fillRect(12,101,456,48,bg);
    text(v,240,125,5,white,MC_DATUM);
  }
  if(!force) return;
  screen.fillRect(0,153,480,112,bg);
  if(!stopwatchMode) {
    button("-1 min",12,155,144,48,panel,white,2);
    button("+1 min",168,155,144,48,panel,white,2);
    button("+5 min",324,155,144,48,panel,white,2);
  } else text("Hours : minutes : seconds",240,177,2,muted,MC_DATUM);
  bool running=stopwatchMode?watchRunning:timerRunning;
  button(running?"Pause":"Start",12,215,222,48,running?orange:green,bg,3);
  button("Reset",246,215,222,48,panel,white,3);
}
void drawTools() {
  drawHeader("Time tools");
  button("Timer",12,45,222,48,stopwatchMode?panel:orange,stopwatchMode?white:bg,3);
  button("Stopwatch",246,45,222,48,stopwatchMode?orange:panel,stopwatchMode?bg:white,3);
  toolsCache="";
  paintTools(true);
}
void tapTools(int x,int y) {
  if(y>=45 && y<93) { stopwatchMode=x>=240; drawTools(); return; }
  if(!stopwatchMode && y>=155 && y<203) {
    if(timerRunning) return;
    if(x<160) timerMs=timerMs>60000?timerMs-60000:0;
    else {
      timerMs+=x<320?60000ULL:300000ULL;
      if(timerMs>86399000ULL) timerMs=86399000ULL;
    }
    paintTools(true); return;
  }
  if(y>=215 && y<263) {
    if(x<240) {
      if(stopwatchMode) watchRunning=!watchRunning;
      else if(timerMs>0) timerRunning=!timerRunning;
    } else {
      if(stopwatchMode) { watchRunning=false; watchMs=0; }
      else { timerRunning=false; timerMs=300000; timerAlert=false; }
    }
    paintTools(true);
  }
}
void tickTools() {
  uint32_t now=millis();
  if(!toolsTick) toolsTick=now;
  uint32_t delta=now-toolsTick;
  toolsTick=now;
  if(watchRunning) watchMs+=delta;
  if(timerRunning) {
    if(delta>=timerMs) { timerMs=0; timerRunning=false; timerAlert=true; }
    else timerMs-=delta;
  }
  if(timerAlert && !receivingAnswer && viewMode!=1 && viewMode!=2 && viewMode!=6) {
    timerAlert=false;
    viewMode=6;
    releaseGraphics();
    screen.fillScreen(bg);
    text("Timer finished",240,85,4,orange,MC_DATUM);
    text("Time is up",240,140,3,white,MC_DATUM);
    button("OK",80,200,320,60,orange,bg,3);
  }
}
//Initialize the display, memory, UART and Wi-Fi

void setup() {
  Serial.begin(115200);
  uartBuffer.reserve(528);
  usbBuffer.reserve(528);
  incomingAnswer.reserve(
    maxAnswerBytes + 8
  );

  lastAnswer.reserve(
    maxAnswerBytes + 8
  );
  Serial2.setRxBufferSize(8192);
  Serial2.begin(
    9600,
    SERIAL_8N1,
    screenRxPin,
    -1
  );

  pinMode(
    backlightPin,
    OUTPUT
  );

  digitalWrite(
    backlightPin,
    HIGH
  );

  screen.init();
  screen.setRotation(1);

  touch.begin();
  touch.setRotation(1);

  loadNotes();
  medicineLoad();
  wifiStore.begin("robi_wifi", false);
  wifiSavedSSID = wifiStore.getString("ssid", "");
  wifiSavedPassword = wifiStore.getString("pass", "");
  if (wifiSavedSSID.length()) wifiUiMessage = "Connecting to saved Wi-Fi";

  weatherJobs = xQueueCreate(
    1,
    sizeof(uint8_t)
  );

  weatherResults = xQueueCreate(
    1,
    sizeof(WeatherResult)
  );

  bool taskReady = false;

  if (
    weatherJobs &&
    weatherResults
  ) {
    taskReady =
      xTaskCreatePinnedToCore(
        weatherTask,
        "RobiWeather",
        8192,
        nullptr,
        1,
        nullptr,
        0
      ) == pdPASS;
  }

  if (!taskReady) {
    if (weatherJobs) {
      vQueueDelete(weatherJobs);
    }

    if (weatherResults) {
      vQueueDelete(weatherResults);
    }

    weatherJobs = nullptr;
    weatherResults = nullptr;

    weatherMessage =
      "Weather unavailable";

    Serial.println(
      "Cannot create weather task"
    );
  }

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (wifiSavedSSID.length()) {
    WiFi.begin(wifiSavedSSID.c_str(),
               wifiSavedPassword.length() ? wifiSavedPassword.c_str() : nullptr);
  } else {
    wifiUiMessage = "Open Settings to connect";
  }

  configTzTime(
    "EET-2EEST,M3.5.0/3,M10.5.0/4",
    "pool.ntp.org",
    "time.google.com"
  );

  drawPage();
  paintPage(true);

  Serial.println(
    "ROBI DISPLAY READY"
  );

  Serial.println(
    "English accessible interface"
  );

  Serial.println(
    "Touch debounce enabled"
  );

  Serial.println(
    "Bluetooth and sound disabled"
  );
}
//Update the interface, time, reminders and incoming messages
void loop() {
  readPort(
    Serial2,
    uartBuffer,
    uartOverflow
  );

  readPort(
    Serial,
    usbBuffer,
    usbOverflow
  );

  updateClock();
  updateNetwork();
  wifiSettingsTick();
  medicineTick();
  medicineRemoteTick();
  tickTools();

  if (
    receivingAnswer &&
    millis() - lastAnswerPartAt > 15000
  ) {
    receivingAnswer = false;

    Serial.println(
      "AI answer transfer timeout"
    );

    if (
      viewMode == 1 ||
      viewMode == 2
    ) {
      closeOverlay();
    }
  }

  if (
    viewMode == 1 ||
    viewMode == 2
  ) {
    updateEyes();
  }
  else {
    updateTouch();

    if (viewMode == 0) {
      paintPage(false);
    }
  }

  delay(5);
}
