//Reads sensors, manages Wi-Fi, records questions, plays speech and sends data to the display
//Requires Arduino ESP32 3.x. The DS3231 clock is synchronized using NTP
//Libraries for hardware, sensors, networking and audio
#include <Arduino.h>
#include <esp_system.h>
#include <Preferences.h>
#include <ESP_I2S.h>
#include <Wire.h>
#include <RTClib.h>
#include <time.h>
#include <esp_sntp.h>
#include <atomic>
#include <stdlib.h>
#include <DHT.h>
#include <BH1750.h>
#include <MAX30105.h>
#include <spo2_algorithm.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ArduinoJson.h>
#include <esp_timer.h>
#include <math.h>
#include <string.h>

//FreeRTOS runs the voice task separately from the main sensor loop
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

//SPEAKER AND AUDIO OUTPUT

//MAX98357A - BCLK = GPIO25, LRC = GPIO26, DIN = GPIO33
const int speakerBclk = 25;
const int speakerLrc = 26;
const int speakerDin = 33;
const int speakerRate = 24000; 
I2SClass speaker;
bool speakerReady = false;
//Track waiting time for the cloud text-to-speech request
volatile bool robiTtsHttpPending = false;
volatile uint32_t robiTtsHttpStarted = 0;

//WI-FI AND SERVER

//Wi-Fi settings are saved in non-volatile memory
const char* robotToken = "60110012210Karina.Piir.5503678.49805202229";
const char* serverAddress = "https://robi-server.onrender.com";

//SENSOR ESP32 CONNECTIONS
//DHT11 data, MAX9814 analog signal and UART transmit pin
const int dhtPin = 27;
const int micPin = 34;
const int txPin = 17;
//Shared I2C bus for the BH1750, MAX30102 and DS3231
const int sdaPin = 21;
const int sclPin = 22;
//Normally open button - GPIO4 -> button -> GND
const int buttonPin = 4;

//SENSOR VALUES

//The MAX30105 library class supports the MAX30102 sensor
DHT dht(dhtPin, DHT11);
BH1750 lightSensor;
MAX30105 pulseSensor;
//Track sensor availability; NAN means an unavailable measurement
bool lightWorks = false;
bool pulseWorks = false;
float temperature = NAN;
float humidity = NAN;
float light = NAN;

//HEART RATE AND SPO2

//Use 100 samples and update the window with 25 new samples
const int pulseSamples = 100;
const int newSamplesPerCalculation = 25;
//An infrared reading below this threshold means no finger is detected
const uint32_t fingerThreshold = 50000;

uint32_t irValues[pulseSamples];
uint32_t redValues[pulseSamples];

int sampleCount = 0;
bool fingerPresent = false;
//A value of -1 means no valid result. These are prototype readings, not medical measurements
int32_t heartRate = -1;
int32_t oxygen = -1;
int8_t heartRateValid = 0;
int8_t oxygenValid = 0;

//MICROPHONE AND RECORDING SETTINGS

//8 kHz sampling. each frame lasts 20 ms, with 200 ms of pre-recorded audio
const int audioRate = 8000;
const int audioPeriodUs = 1000000 / audioRate;
const int frameSamples = 160;
const int preSamples = 1600;

//Both recordings last 3 seconds and share one WAV buffer
const int wakeSamples = audioRate * 3;
const int questionSamples = audioRate * 3;

//Require two loud frames before recording. Wait up to 8 seconds for the question to start
const int voiceThreshold = 150;
const int requiredLoudFrames = 2;
const uint32_t questionWaitMs = 8000;

uint8_t* wavBuffer = nullptr;

//Circular buffer keeps the beginning of speech before sound detection
int16_t preAudio[preSamples];
int16_t micFrame[frameSamples];

int prePosition = 0;
int preCount = 0;
float micMiddle = 2048.0f;
uint32_t missedSamples = 0;
uint32_t readSamples = 0;
esp_timer_handle_t micTimer = nullptr;
volatile int micActivity = 0;
volatile int micDifference = 0;
volatile bool voiceBusy = false;
bool buttonActivated = false;



//WI-FI PAIRING AND REMINDERS

//The display uses this protected access point to send network settings and alerts
const char* robiPairApSsid = "Robi-Link-6C6886";
const char* robiPairPassword = "p4WekWQtSjX7yOAJVMutuKAJ";
WebServer robiProvisionServer(80);
Preferences wifiStore;
//Store new Wi-Fi settings temporarily until the connection succeeds
String wifiSavedSSID, wifiSavedPassword;
String wifiCandidateSSID, wifiCandidatePassword;
bool wifiCandidateActive = false;
bool wifiApplyStarted = false;
uint32_t wifiCandidateStarted = 0;
uint32_t wifiApplyAt = 0;
bool wifiWasConnected = false;
bool wifiClearPending = false;
uint32_t wifiClearAt = 0;

//LED on sensor board - GPIO16 -> 330 ohm resistor -> LED -> GND
const int medicineLedPin = 16;
//Pass medicine reminder text to the voice task through a queue
QueueHandle_t medicineVoiceQueue = nullptr;
struct MedicineVoiceMessage { char text[192]; };
bool medicineLedActive = false;
uint32_t medicineLedStarted = 0;
uint32_t medicineActiveAlertId = 0;
uint32_t medicineLastQueuedAlertId = 0;
uint32_t medicineLastBlink = 0;
bool medicineLedHigh = false;
//Blink the LED every 450 ms and stop after about three minutes
void medicineLedTick() {
  if (!medicineLedActive || millis()-medicineLedStarted>180000UL) {
    if(medicineLedHigh) digitalWrite(medicineLedPin,LOW);
    medicineLedActive=false;
    medicineLedHigh=false;
    return;
  }
  if (millis()-medicineLastBlink >= 450UL) {
    medicineLastBlink=millis();
    medicineLedHigh=!medicineLedHigh;
    digitalWrite(medicineLedPin,medicineLedHigh?HIGH:LOW);
  }
}
//Accept a medicine alert from the display after checking its pairing password
void robiHandleMedicineAlert() {
  JsonDocument data;
  if(deserializeJson(data,robiProvisionServer.arg("plain")) ||
     String(data["pair"] | "")!=robiPairPassword) {
    robiProvisionServer.send(403,"text/plain","Denied");return;
  }
  String name=String(data["text"] | "");
  uint32_t alertId=data["id"] | (uint32_t)0;
  if(name.isEmpty() || name.length()>180 || alertId==0) {
    robiProvisionServer.send(400,"text/plain","Invalid reminder text or ID");return;
  }
  //The alert ID prevents repeating the same spoken notification on a retry
  if(alertId==medicineLastQueuedAlertId) {
    robiProvisionServer.send(200,"text/plain","ALREADY QUEUED");return;
  }
  medicineLedActive=true;
  medicineLedStarted=millis();
  medicineLastBlink=0;
  medicineActiveAlertId=alertId;
  //Queue the speech instead of using the speaker in the HTTP handler
  MedicineVoiceMessage message={};
  name.toCharArray(message.text,sizeof(message.text));
  bool accepted=medicineVoiceQueue && xQueueSend(medicineVoiceQueue,&message,0)==pdTRUE;
  if(accepted) {
    medicineLastQueuedAlertId=alertId;
    Serial.print("MEDICINE voice queued (English): ");
    Serial.println(name);
  } else {
    Serial.println("MEDICINE: speech queue busy; display will retry");
  }
  robiProvisionServer.send(accepted?200:503,"text/plain",accepted?"ALERT":"Speaker queue busy");
}
//Stop the LED when the display confirms Taken or Snooze for this alert
void robiHandleMedicineAck() {
  JsonDocument data;
  if(deserializeJson(data,robiProvisionServer.arg("plain")) ||
     String(data["pair"] | "")!=robiPairPassword) {
    robiProvisionServer.send(403,"text/plain","Denied");return;
  }
  uint32_t alertId=data["id"] | (uint32_t)0;
  if (alertId==medicineActiveAlertId) {
    medicineLedActive=false;
    medicineLedHigh=false;
    digitalWrite(medicineLedPin,LOW);
    Serial.println("MEDICINE: LED stopped by Taken/Snooze");
  }
  robiProvisionServer.send(200,"text/plain","OK");
}

//Check and accept new Wi-Fi credentials received from the display
void robiHandleProvision() {
  if (robiProvisionServer.method() != HTTP_POST) {
    robiProvisionServer.send(405, "text/plain", "POST required");
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, robiProvisionServer.arg("plain"))) {
    robiProvisionServer.send(400, "text/plain", "Invalid JSON");
    return;
  }
  String pairing = doc["pair"] | "";
  String ssid = doc["ssid"] | "";
  String pass = doc["pass"] | "";
  if (pairing != robiPairPassword) {
    robiProvisionServer.send(403, "text/plain", "Invalid pairing secret");
    return;
  }
  if (ssid.isEmpty() || ssid.length() > 32 || pass.length() > 63) {
    robiProvisionServer.send(400, "text/plain", "Invalid Wi-Fi credentials");
    return;
  }
  wifiCandidateSSID = ssid;
  wifiCandidatePassword = pass;
  wifiCandidateActive = true;
  wifiApplyStarted = false;
  wifiApplyAt = millis() + 1800UL;  // send reply before AP channel may change
  wifiCandidateStarted = millis();
  robiProvisionServer.send(200, "text/plain", "ACCEPTED");
  Serial2.println("WIFI;SENSOR;RECEIVED");
}
//Forget the saved Wi-Fi network and clear its settings from memory
void robiHandleClear() {
  JsonDocument doc;
  if (deserializeJson(doc, robiProvisionServer.arg("plain")) ||
      String(doc["pair"] | "") != robiPairPassword) {
    robiProvisionServer.send(403, "text/plain", "Denied");
    return;
  }
  wifiStore.remove("ssid");
  wifiStore.remove("pass");
  wifiSavedSSID = "";
  wifiSavedPassword = "";
  wifiCandidateActive = false;
  wifiCandidatePassword = "";
  robiProvisionServer.send(200, "text/plain", "CLEARED");
  Serial2.println("WIFI;SENSOR;CLEARED");
  wifiClearPending = true;
  wifiClearAt = millis() + 1800UL; 
}
bool sensorApReady = false;
uint32_t sensorApLastTry = 0;
uint32_t sensorStaLastTry = 0;
//Keep access point and station modes active at the same time
void sensorStartAP() {
  sensorApLastTry = millis();
  WiFi.mode(WIFI_AP_STA);
  sensorApReady = WiFi.softAP(robiPairApSsid, robiPairPassword, 1, 0, 1);
  Serial.printf("SENSOR AP: %s, IP=%s\n", sensorApReady ? "READY" : "FAILED", WiFi.softAPIP().toString().c_str());
}
//Handle network requests, reconnection attempts and status messages
void sensorWifiTick() {
  if (!sensorApReady && millis() - sensorApLastTry >= 10000UL) sensorStartAP();
  //Wait for the AP to become visible before connecting to the saved network
  if (!wifiCandidateActive && !wifiClearPending && wifiSavedSSID.length() &&
      WiFi.status() != WL_CONNECTED && WiFi.softAPgetStationNum() == 0 &&
      millis() - sensorStaLastTry >= 60000UL) {
    sensorStaLastTry = millis();
    WiFi.disconnect(false, false);
    WiFi.begin(wifiSavedSSID.c_str(), wifiSavedPassword.isEmpty() ? nullptr : wifiSavedPassword.c_str());
    Serial.println("SENSOR WIFI: trying saved network");
  }
  static uint32_t lastApLog = 0;
  if (millis() - lastApLog >= 15000UL) {
    lastApLog = millis();
    Serial.printf("SENSOR AP: mode=%d, clients=%d, station=%d, IP=%s\n", (int)WiFi.getMode(), (int)WiFi.softAPgetStationNum(), (int)WiFi.status(), WiFi.softAPIP().toString().c_str());
  }
  robiProvisionServer.handleClient();
  if (wifiClearPending && millis() >= wifiClearAt) {
    wifiClearPending = false;
    WiFi.disconnect(false, true);
  }
  //Test the new network, then save it on success or return to the previous one
  if (wifiCandidateActive) {
    if (!wifiApplyStarted && millis() >= wifiApplyAt) {
      wifiApplyStarted = true;
      sensorStaLastTry = millis();
      WiFi.disconnect(false, false);
      //Do not switch to station-only mode: this would disable the pairing AP
      WiFi.begin(wifiCandidateSSID.c_str(),
                 wifiCandidatePassword.isEmpty() ? nullptr : wifiCandidatePassword.c_str());
    } else if (wifiApplyStarted &&
               WiFi.status() == WL_CONNECTED && WiFi.SSID() == wifiCandidateSSID) {
      wifiStore.putString("ssid", wifiCandidateSSID);
      wifiStore.putString("pass", wifiCandidatePassword);
      wifiSavedSSID = wifiCandidateSSID;
      wifiSavedPassword = wifiCandidatePassword;
      wifiCandidatePassword = "";
      wifiCandidateActive = false;
      Serial2.println("WIFI;SENSOR;SAVED");
    } else if (wifiApplyStarted && millis() - wifiCandidateStarted > 23000UL) {
      wifiCandidateActive = false;
      wifiCandidatePassword = "";
      Serial2.println("WIFI;SENSOR;FAIL");
      if (wifiSavedSSID.length())
        WiFi.begin(wifiSavedSSID.c_str(),
                   wifiSavedPassword.isEmpty() ? nullptr : wifiSavedPassword.c_str());
    }
  }
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != wifiWasConnected) {
    wifiWasConnected = connected;
    Serial2.println(connected ? "WIFI;SENSOR;UP" : "WIFI;SENSOR;DOWN");
  }
  static uint32_t lastIpSent=0;
  if(connected && (lastIpSent==0 || millis()-lastIpSent>=15000UL)) {
    lastIpSent=millis();
    Serial2.println("WIFI;SENSOR;IP;" + WiFi.localIP().toString());
  }
}


// PHYSICAL BUTTON
//Protect the shared button state used by the main loop and voice task
portMUX_TYPE buttonMux = portMUX_INITIALIZER_UNLOCKED;
bool buttonAllowed = false;
bool buttonPending = false;

//Allow activation only when the voice task is ready
void allowButton(bool enabled) {
  portENTER_CRITICAL(&buttonMux);
  buttonAllowed = enabled;
  buttonPending = false;
  portEXIT_CRITICAL(&buttonMux);
}
//Read and clear the pending button request safely.
bool takeButtonRequest() {
  portENTER_CRITICAL(&buttonMux);
  bool requested = buttonPending;
  buttonPending = false;
  portEXIT_CRITICAL(&buttonMux);
  return requested;
}
//Debounce the button for 40 ms and accept only one activation per press
void updateButton() {
  static bool initialized = false;
  static int lastRaw = HIGH;
  static int stableState = HIGH;
  static bool armed = false;
  static uint32_t changedAt = 0;
  int raw = digitalRead(buttonPin);
  uint32_t now = millis();

  if (!initialized) {
    initialized = true;
    lastRaw = raw;
    stableState = raw;
    armed = raw == HIGH;
    changedAt = now;
    return;
  }

  if (raw != lastRaw) {
    lastRaw = raw;
    changedAt = now;
  }

  if (now - changedAt < 40) {
    return;
  }

  if (raw == stableState) {
    return;
  }

  stableState = raw;

  if (stableState == HIGH) {
    armed = true;
    return;
  }

  if (!armed) {
    return;
  }

  armed = false;

  bool accepted = false;

  portENTER_CRITICAL(&buttonMux);

  if (buttonAllowed && !buttonPending) {
    buttonPending = true;
    buttonAllowed = false;
    accepted = true;
  }

  portEXIT_CRITICAL(&buttonMux);

  Serial.println(
    accepted
      ? "Button pressed: activating Robi"
      : "Button ignored: Robi is busy or not ready"
  );
}

//DISPLAY EVENTS
//Events sent to the display: listening, processing, finished and answer text
enum ScreenEventType {
  EVENT_LISTEN,
  EVENT_PROCESSING,
  EVENT_DONE,
  EVENT_ANSWER
};

struct ScreenEvent {
  ScreenEventType type;
  char text[4097];
};
//Declare the function after defining the event type
void queueScreenEvent(
  ScreenEventType type,
  const String& text
);
QueueHandle_t screenQueue = nullptr;

//TIMING AND EVENT QUEUE
//Last execution times for periodic functions in the main loop
uint32_t lastClimateRead = 0;
uint32_t lastSendTime = 0;
uint32_t lastDebugTime = 0;
uint32_t lastSensorRetryTime = 0;
uint32_t lastHeartbeatTime = 0;
const uint32_t sensorRetryIntervalMs = 10000;

String commandBuffer;
bool commandOverflow = false;
//Queue an event for the main loop to send over UART.
void queueScreenEvent(
  ScreenEventType type,
  const String& text
) {
  if (!screenQueue) {
    return;
  }

  ScreenEvent event = {};
  event.type = type;
  text.toCharArray(event.text, sizeof(event.text));

  if (
    xQueueSend(
      screenQueue,
      &event,
      pdMS_TO_TICKS(1000)
    ) != pdTRUE
  ) {
    Serial.println("Screen event queue is full");
  }
}

//WAV HEADER
//Write a 16-bit value in little-endian byte order
void write16(uint8_t* target, uint16_t value) {
  target[0] = value & 0xFF;
  target[1] = (value >> 8) & 0xFF;
}
//Write a 32-bit value in little-endian byte order
void write32(uint8_t* target, uint32_t value) {
  target[0] = value & 0xFF;
  target[1] = (value >> 8) & 0xFF;
  target[2] = (value >> 16) & 0xFF;
  target[3] = (value >> 24) & 0xFF;
}
//Build the 44-byte WAV header for the recorded 16-bit mono audio
void makeWavHeader(int samples) {
  uint32_t dataBytes = samples * 2;
  memset(wavBuffer, 0, 44);
  memcpy(wavBuffer, "RIFF", 4);
  write32(wavBuffer + 4, 36 + dataBytes);
  memcpy(wavBuffer + 8, "WAVE", 4);
  memcpy(wavBuffer + 12, "fmt ", 4);
  write32(wavBuffer + 16, 16);
  write16(wavBuffer + 20, 1);
  write16(wavBuffer + 22, 1);
  write32(wavBuffer + 24, audioRate);
  write32(wavBuffer + 28, audioRate * 2);
  write16(wavBuffer + 32, 2);
  write16(wavBuffer + 34, 16);
  memcpy(wavBuffer + 36, "data", 4);
  write32(wavBuffer + 40, dataBytes);
}

//MICROPHONE TIMER
//Notify the voice task when it is time to read the next microphone sample
void micTimerCallback(void* argument) {
  TaskHandle_t task = (TaskHandle_t)argument;
  xTaskNotifyGive(task);
}
//Start periodic sampling and reset its counters
bool startMicrophone() {
  ulTaskNotifyTake(pdTRUE, 0);

  missedSamples = 0;
  readSamples = 0;

  return esp_timer_start_periodic(
    micTimer,
    audioPeriodUs
  ) == ESP_OK;
}

//Stop sampling and clear any remaining notifications
void stopMicrophone() {
  esp_timer_stop(micTimer);
  vTaskDelay(pdMS_TO_TICKS(2));
  ulTaskNotifyTake(pdTRUE, 0);
}


//SPEECH DETECTION AND RECORDING
//Read an audio frame and convert the analog signal into 16-bit PCM samples
bool readMicFrame() {
  int minimum = 4095;
  int maximum = 0;

  for (int i = 0; i < frameSamples; i++) {
    uint32_t notifications = ulTaskNotifyTake(
      pdTRUE,
      pdMS_TO_TICKS(200)
    );

    if (notifications == 0) {
      Serial.println("Microphone sampling timeout");
      return false;
    }

    if (notifications > 1) {
      missedSamples += notifications - 1;
    }

    int raw = analogRead(micPin);
    readSamples++;

    minimum = min(minimum, raw);
    maximum = max(maximum, raw);

    //Remove the microphone DC offset and limit values to the PCM16 range
    micMiddle += (raw - micMiddle) * 0.002f;

    int pcm = (int)((raw - micMiddle) * 16.0f);
    pcm = constrain(pcm, -32768, 32767);

    micFrame[i] = (int16_t)pcm;
  }

  micDifference = maximum - minimum;

  micActivity = constrain(
    (int)map(micDifference, 0, 1800, 0, 100),
    0,
    100
  );

  return true;
}

//Keep the most recent audio samples in a circular buffer
void savePreAudio() {
  for (int i = 0; i < frameSamples; i++) {
    preAudio[prePosition] = micFrame[i];
    prePosition = (prePosition + 1) % preSamples;

    if (preCount < preSamples) {
      preCount++;
    }
  }
}
bool waitForSpeech(
  uint32_t timeoutMs,
  bool allowPhysicalButton
) {
  prePosition = 0;
  preCount = 0;

  int loudFrames = 0;
  uint32_t started = millis();

  while (WiFi.status() == WL_CONNECTED) {
    if (medicineVoiceQueue && uxQueueMessagesWaiting(medicineVoiceQueue)>0) return false;
    if (allowPhysicalButton && takeButtonRequest()) {
      buttonActivated = true;
      return true;
    }

    if (
      timeoutMs > 0 &&
      millis() - started >= timeoutMs
    ) {
      Serial.println("No speech within waiting period");
      return false;
    }

    if (!readMicFrame()) {
      return false;
    }

    savePreAudio();

    if (micDifference >= voiceThreshold) {
      loudFrames++;
    } else {
      loudFrames = 0;
    }

    if (loudFrames >= requiredLoudFrames) {
      Serial.println("Sound detected. Recording...");
      return true;
    }
  }

  Serial.println("WiFi disconnected while waiting");
  return false;
}

//Copy the pre-recorded audio and collect the remaining samples
//A button press can interrupt the wake recording, but not a question
bool recordAudio(
  int targetSamples,
  size_t& wavSize,
  bool allowPhysicalButton
) {
  int16_t* output =
    reinterpret_cast<int16_t*>(wavBuffer + 44);

  int count = 0;

  int oldest =
    (prePosition - preCount + preSamples) % preSamples;

  for (int i = 0; i < preCount; i++) {
    output[count++] = preAudio[
      (oldest + i) % preSamples
    ];
  }
  uint32_t missedBefore = missedSamples;
  uint32_t readBefore = readSamples;
  while (count < targetSamples) {
    if (allowPhysicalButton && takeButtonRequest()) {
      buttonActivated = true;
      return false;
    }

    if (!readMicFrame()) {
      return false;
    }

    int copyCount = min(
      frameSamples,
      targetSamples - count
    );

    memcpy(
      output + count,
      micFrame,
      copyCount * sizeof(int16_t)
    );

    count += copyCount;
  }

  uint32_t lost = missedSamples - missedBefore;
  uint32_t taken = readSamples - readBefore;

  Serial.printf(
    "Audio samples: %d, delayed samples: %lu\n",
    count,
    (unsigned long)lost
  );
  if (taken > 0 && lost > taken / 20) {
    Serial.println("Audio timing error: more than 5%");
    return false;
  }
  makeWavHeader(count);
  wavSize = 44 + count * sizeof(int16_t);
  return true;
}

//MULTIPART AUDIO STREAM
//Stream the form header, WAV data and closing boundary without duplicating the audio in RAM
class AudioUploadStream : public Stream {
 public:
  AudioUploadStream(
    const String& beginning,
    const uint8_t* audio,
    size_t audioLength,
    const String& ending
  )
    : beginning_(beginning),
      audio_(audio),
      audioLength_(audioLength),
      ending_(ending),
      position_(0) {
  }

  size_t totalSize() const {
    return beginning_.length()
      + audioLength_
      + ending_.length();
  }

  int available() override {
    return (int)(totalSize() - position_);
  }

  //Return the next byte from the correct part of the stream without moving forward
  int peek() override {
    if (position_ >= totalSize()) {
      return -1;
    }

    if (position_ < beginning_.length()) {
      return (uint8_t)beginning_[position_];
    }

    size_t offset = position_ - beginning_.length();

    if (offset < audioLength_) {
      return audio_[offset];
    }

    return (uint8_t)ending_[offset - audioLength_];
  }

  int read() override {
    int value = peek();

    if (value >= 0) {
      position_++;
    }

    return value;
  }

  void flush() override {
  }

  size_t write(uint8_t) override {
    return 0;
  }

 private:
  const String& beginning_;
  const uint8_t* audio_;
  size_t audioLength_;
  const String& ending_;
  size_t position_;
};


// AUDIO REQUESTS TO THE SERVER
//Upload a WAV recording to /wake or /question and read its JSON response
bool postAudio(
  const char* path,
  size_t wavSize,
  JsonDocument& result
) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Request failed: WiFi disconnected");
    return false;
  }

  Serial.println();
  Serial.println("===== SERVER CONNECTION CHECK =====");

  Serial.print("ESP32 IP: ");
  Serial.println(WiFi.localIP());

  Serial.printf(
    "WiFi signal: %d dBm\n",
    WiFi.RSSI()
  );

  Serial.printf(
    "Free heap: %lu bytes\n",
    (unsigned long)ESP.getFreeHeap()
  );

  Serial.printf(
    "Largest free block: %lu bytes\n",
    (unsigned long)ESP.getMaxAllocHeap()
  );

  WiFiClientSecure connection;

  //Prototype setting: TLS certificate verification is disabled
  connection.setInsecure();
  connection.setHandshakeTimeout(30);

  HTTPClient http;
  http.setConnectTimeout(30000);
  http.setTimeout(60000);
  http.setReuse(false);

  String url = String(serverAddress) + path;

  Serial.print("Request URL: ");
  Serial.println(url);

  if (!http.begin(connection, url)) {
    Serial.println("HTTPS initialization failed");
    return false;
  }

  //Create a multipart form with an audio file and authenticate the device
  String boundary = "RobiAudioBoundary2026";

  String beginning =
    String("--") + boundary + "\r\n"
    "Content-Disposition: form-data; "
    "name=\"audio\"; filename=\"recording.wav\"\r\n"
    "Content-Type: audio/wav\r\n\r\n";

  String ending =
    String("\r\n--") + boundary + "--\r\n";

  http.addHeader(
    "Content-Type",
    String("multipart/form-data; boundary=") + boundary
  );

  http.addHeader("X-Robi-Token", robotToken);

  AudioUploadStream upload(
    beginning,
    wavBuffer,
    wavSize,
    ending
  );

  Serial.printf(
    "WAV size: %lu bytes\n",
    (unsigned long)wavSize
  );

  uint32_t started = millis();

  int status = http.sendRequest(
    "POST",
    &upload,
    upload.totalSize()
  );

  Serial.printf(
    "Request duration: %lu ms\n",
    (unsigned long)(millis() - started)
  );

  Serial.printf("HTTP result: %d\n", status);

  //Log connection errors for troubleshooting
  if (status <= 0) {
    Serial.print("HTTPClient error: ");
    Serial.println(HTTPClient::errorToString(status));

    char errorText[256] = {};

    int tlsError = connection.lastError(
      errorText,
      sizeof(errorText)
    );

    Serial.printf("TLS error code: %d\n", tlsError);
    Serial.print("TLS error text: ");
    Serial.println(errorText);

    http.end();
    return false;
  }

  String response = http.getString();
  http.end();

  Serial.print("Server response: ");
  Serial.println(response);

  if (status != 200) {
    return false;
  }

  //Convert the server response from JSON into usable fields
  DeserializationError error =
    deserializeJson(result, response);

  if (error) {
    Serial.print("JSON error: ");
    Serial.println(error.c_str());
    return false;
  }

  return true;
}

//WI-FI CONNECTION
//Wait for the internet connection unless a medicine alert needs attention
bool waitForWifi() {
  while (WiFi.status() != WL_CONNECTED) {
    if (medicineVoiceQueue && uxQueueMessagesWaiting(medicineVoiceQueue)>0) return false;
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  return true;
}

//SPEECH PLAYBACK
//Play a short test tone after the I2S speaker starts
void testBeep() {
  if (!speakerReady) return;
  int16_t block[256]; // 128 stereo frames
  float phase = 0;
  for (int j = 0; j < 20; j++) {
    for (int i = 0; i < 128; i++) {
      int16_t v = (int16_t)(sin(phase) * 2200);
      block[2 * i] = v;
      block[2 * i + 1] = v;
      phase += 2 * PI * 550 / speakerRate;
      if (phase > 2 * PI) phase -= 2 * PI;
    }
    speaker.write((uint8_t*)block, sizeof(block));
  }
  memset(block, 0, sizeof(block));
  speaker.write((uint8_t*)block, sizeof(block));
}

//Notify the server when a speech playback attempt has ended
void tellServerPlaybackFinished() {
  if (WiFi.status() != WL_CONNECTED) return;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(15000);
  http.setTimeout(15000);

  if (!http.begin(client, String(serverAddress) + "/playback-done")) return;
  http.addHeader("X-Robi-Token", robotToken);
  int status = http.POST("");
  Serial.printf("Playback done HTTP: %d\n", status);
  http.end();
}

uint16_t robiLE16(const uint8_t* v) {
  return (uint16_t)v[0] | ((uint16_t)v[1] << 8);
}
uint32_t robiLE32(const uint8_t* v) {
  return (uint32_t)v[0] | ((uint32_t)v[1] << 8) |
         ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24);
}

//Read the requested number of bytes, with a timeout if no new data arrives
bool robiStreamReadExact(WiFiClient* stream, uint8_t* dest,
                         size_t count, uint32_t idleTimeoutMs = 20000UL) {
  size_t done = 0;
  uint32_t lastData = millis();
  while (done < count) {
    int available = stream->available();
    if (available > 0) {
      size_t take = min((size_t)available, count - done);
      int got = stream->read(dest + done, take);
      if (got > 0) {
        done += (size_t)got;
        lastData = millis();
        continue;
      }
    }
    if (!stream->connected() && stream->available() <= 0) {
      Serial.printf("TTS: stream closed early (%u/%u bytes)\n",
                    (unsigned)done, (unsigned)count);
      return false;
    }
    if (millis() - lastData >= idleTimeoutMs) {
      Serial.printf("TTS: stream timeout (%u/%u bytes)\n",
                    (unsigned)done, (unsigned)count);
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  return true;
}

//Skip unwanted WAV metadata in small blocks to save RAM
bool robiStreamSkip(WiFiClient* stream, uint32_t count) {
  uint8_t scratch[256];
  while (count > 0) {
    size_t take = min((size_t)count, sizeof(scratch));
    if (!robiStreamReadExact(stream, scratch, take)) return false;
    count -= (uint32_t)take;
  }
  return true;
}

//Validate the WAV header and locate the PCM data without loading the complete file
bool robiReadWavHeader(WiFiClient* stream,
                       uint32_t httpBodyBytes,
                       uint32_t& pcmBytes) {
  pcmBytes = 0;
  if (httpBodyBytes < 44 || httpBodyBytes > 1400000UL) {
    Serial.println("TTS: invalid HTTP WAV body size");
    return false;
  }

  uint8_t riff[12];
  if (!robiStreamReadExact(stream, riff, sizeof(riff))) return false;
  if (memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
    Serial.println("TTS: response is not a RIFF/WAVE file");
    return false;
  }

  uint32_t consumed = sizeof(riff);
  bool fmtValid = false;
  for (int i = 0; i < 32; ++i) {
    if (consumed > httpBodyBytes || httpBodyBytes - consumed < 8) {
      Serial.println("TTS: truncated WAV chunk header");
      return false;
    }

    uint8_t chunk[8];
    if (!robiStreamReadExact(stream, chunk, sizeof(chunk))) return false;
    consumed += sizeof(chunk);
    uint32_t declaredSize = robiLE32(chunk + 4);
    uint32_t remaining = httpBodyBytes - consumed;

    if (memcmp(chunk, "fmt ", 4) == 0) {
      if (declaredSize < 16 || declaredSize > remaining) {
        Serial.println("TTS: invalid WAV fmt size");
        return false;
      }
      uint8_t fmt[16];
      if (!robiStreamReadExact(stream, fmt, sizeof(fmt))) return false;
      consumed += sizeof(fmt);

      uint16_t encoding = robiLE16(fmt);
      uint16_t channels = robiLE16(fmt + 2);
      uint32_t rate = robiLE32(fmt + 4);
      uint16_t bits = robiLE16(fmt + 14);
      Serial.printf("TTS WAV: %lu Hz, %u channel(s), %u bits, encoding %u\n",
                    (unsigned long)rate, (unsigned)channels,
                    (unsigned)bits, (unsigned)encoding);
      fmtValid = (encoding == 1 && channels == 1 &&
                  bits == 16 && rate == (uint32_t)speakerRate);
      if (!fmtValid) {
        Serial.println("TTS: incompatible WAV format (need 24 kHz mono PCM16)");
        return false;
      }
      uint32_t extra = declaredSize - 16 + (declaredSize & 1U);
      if (extra > httpBodyBytes - consumed ||
          !robiStreamSkip(stream, extra)) {
        Serial.println("TTS: truncated WAV fmt extension");
        return false;
      }
      consumed += extra;

    } else if (memcmp(chunk, "data", 4) == 0) {
      if (!fmtValid) {
        Serial.println("TTS: WAV data appears before valid fmt");
        return false;
      }

      //If WAV uses an unknown data size, use the actual remaining HTTP body size
      if (declaredSize == 0xFFFFFFFFUL) {
        pcmBytes = remaining;
        Serial.printf("TTS: WAV data size is streaming placeholder; "
                      "using HTTP remaining %lu bytes\n",
                      (unsigned long)pcmBytes);
      } else {
        if (declaredSize > remaining) {
          Serial.printf("TTS: WAV declares %lu bytes, but only %lu "
                        "are present in HTTP response\n",
                        (unsigned long)declaredSize,
                        (unsigned long)remaining);
          return false;
        }
        pcmBytes = declaredSize;
      }

      if (pcmBytes == 0 || (pcmBytes & 1U) || pcmBytes > 1400000UL) {
        Serial.println("TTS: invalid PCM16 audio byte count");
        return false;
      }
      Serial.printf("TTS: streaming %lu PCM bytes directly to I2S\n",
                    (unsigned long)pcmBytes);
      return true;

    } else {
      if (declaredSize == 0xFFFFFFFFUL || declaredSize > remaining) {
        Serial.println("TTS: invalid WAV metadata chunk size");
        return false;
      }
      uint32_t padded = declaredSize + (declaredSize & 1U);
      if (padded > remaining || !robiStreamSkip(stream, padded)) {
        Serial.println("TTS: truncated WAV metadata chunk");
        return false;
      }
      consumed += padded;
    }
  }
  Serial.println("TTS: WAV data chunk was not found");
  return false;
}

//Request speech from the cloud and play the returned WAV directly through I2S
void speakText(const String& words) {
  if (!speakerReady) {
    Serial.println("TTS: speaker not ready");
    return;
  }
  if (WiFi.status() != WL_CONNECTED || words.isEmpty()) {
    Serial.println("TTS: no WiFi or empty answer");
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(20); 
  HTTPClient http;
  http.setConnectTimeout(20000);
  http.setTimeout(60000);
  http.setReuse(false);

  if (!http.begin(client, String(serverAddress) + "/speech")) {
    Serial.println("TTS: cannot open /speech");
    return;
  }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Robi-Token", robotToken);

  JsonDocument doc;
  doc["text"] = words.substring(0, 900);
  String payload;
  serializeJson(doc, payload);

  Serial.println("TTS: requesting WAV from Render (no SPIFFS)...");
  Serial.printf("TTS: payload=%u bytes; WiFi RSSI=%d dBm; heap=%lu; max block=%lu\n",
                (unsigned)payload.length(), WiFi.RSSI(),
                (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMaxAllocHeap());
  Serial.println("TTS: entering HTTPS POST /speech (watch TTS_WAIT messages)...");
  robiTtsHttpStarted = millis();
  robiTtsHttpPending = true;
  int status = http.POST(payload);
  robiTtsHttpPending = false;
  Serial.printf("TTS: HTTPS POST finished after %lu ms\n",
                (unsigned long)(millis() - robiTtsHttpStarted));
  Serial.printf("TTS HTTP status: %d\n", status);
  if (status != 200) {
    if (status > 0) {
      String error = http.getString();
      Serial.print("TTS: server error: ");
      Serial.println(error.substring(0, 300));
    } else {
      Serial.print("TTS: HTTP client error: ");
      Serial.println(HTTPClient::errorToString(status));
      char tlsErrorText[160] = {};
      int tlsErrorCode = client.lastError(tlsErrorText, sizeof(tlsErrorText));
      Serial.printf("TTS: TLS error code=%d, details=%s\n",
                    tlsErrorCode, tlsErrorText);
    }
    http.end();
    return;
  }
  int bodyBytes = http.getSize();
  if (bodyBytes < 44 || bodyBytes > 1400000) {
    Serial.printf("TTS: unsupported body length %d (need WAV Content-Length)\n",
                  bodyBytes);
    http.end();
    tellServerPlaybackFinished();
    return;
  }
  WiFiClient* stream = http.getStreamPtr();
  uint32_t pcmBytes = 0;
  bool played = false;
  if (stream && robiReadWavHeader(stream, (uint32_t)bodyBytes, pcmBytes)) {
    uint8_t mono[2048];
    int16_t stereo[2048]; 
    uint32_t processed = 0;
    played = true;
    while (processed < pcmBytes) {
      size_t take = min((size_t)(pcmBytes - processed), sizeof(mono));
      if (!robiStreamReadExact(stream, mono, take)) {
        played = false;
        break;
      }
      //Copy each mono sample to both I2S channels before sending it to the amplifier
      size_t frames = take / 2;
      for (size_t i = 0; i < frames; ++i) {
        uint16_t sample = (uint16_t)mono[i * 2] |
                          ((uint16_t)mono[i * 2 + 1] << 8);
        stereo[i * 2]     = (int16_t)sample;
        stereo[i * 2 + 1] = (int16_t)sample;
      }
      size_t outputBytes = frames * 4;
      if (speaker.write((uint8_t*)stereo, outputBytes) != outputBytes) {
        Serial.println("TTS: I2S write failed");
        played = false;
        break;
      }
      processed += (uint32_t)take;
    }
    Serial.printf("TTS: streamed %lu/%lu PCM bytes\n",
                  (unsigned long)processed, (unsigned long)pcmBytes);
    memset(stereo, 0, sizeof(stereo));
    speaker.write((uint8_t*)stereo, 512); // small silence tail
  }

  http.end();
  Serial.println(played ? "TTS: playback finished" : "TTS: playback error");
  tellServerPlaybackFinished();
}


//MEDICINE REMINDER SPEECH
//The local AP and home Wi-Fi share one radio. Wait for the display to disconnect, then restore the home network before requesting cloud speech
bool waitForMedicineInternet() {
  Serial.printf("MEDICINE NET: station status=%d, AP clients=%d, saved Wi-Fi=%s\n",
                (int)WiFi.status(), (int)WiFi.softAPgetStationNum(),
                wifiSavedSSID.isEmpty() ? "NO" : "YES");

  uint32_t apWaitStart = millis();
  while (WiFi.softAPgetStationNum() > 0 &&
         millis() - apWaitStart < 8000UL) {
    vTaskDelay(pdMS_TO_TICKS(250));
  }

  if (wifiSavedSSID.isEmpty()) {
    Serial.println("MEDICINE NET: no saved home Wi-Fi on sensor ESP32");
    return false;
  }

  const uint32_t maxWait = 45000UL;
  const uint32_t retryEvery = 8500UL;
  uint32_t started = millis();
  uint32_t lastReconnect = 0;
  uint32_t onlineSince = 0;

  while (millis() - started < maxWait) {
    bool homeConnected = (WiFi.status() == WL_CONNECTED &&
                          WiFi.SSID() == wifiSavedSSID);
    if (homeConnected) {
      if (onlineSince == 0) onlineSince = millis();
      if (millis() - onlineSince >= 900UL) {
        Serial.print("MEDICINE NET: home Wi-Fi restored; IP=");
        Serial.println(WiFi.localIP());
        return true;
      }
    } else {
      onlineSince = 0;
      if (lastReconnect == 0 || millis() - lastReconnect >= retryEvery) {
        lastReconnect = millis();
        Serial.println("MEDICINE NET: reconnecting sensor ESP32 to home Wi-Fi...");
        WiFi.begin(wifiSavedSSID.c_str(),
                   wifiSavedPassword.isEmpty() ? nullptr : wifiSavedPassword.c_str());
      }
    }
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  Serial.printf("MEDICINE NET: home Wi-Fi unavailable after 45s (status=%d)\n",
                (int)WiFi.status());
  return false;
}

//Take one queued medicine alert, pause voice activation and play the reminder
bool processMedicineVoice() {
  MedicineVoiceMessage event={};
  if(!medicineVoiceQueue || xQueueReceive(medicineVoiceQueue,&event,0)!=pdTRUE) return false;
  allowButton(false);
  voiceBusy=true;
  Serial.print("MEDICINE: voice request received: ");
  Serial.println(event.text);
  Serial.printf("MEDICINE: speaker=%s, network=%d\n",
                speakerReady ? "READY" : "FAILED", (int)WiFi.status());

  if(!speakerReady) {
    Serial.println("MEDICINE: I2S speaker unavailable; check MAX98357A");
  } else if (waitForMedicineInternet()) {
    Serial.println("MEDICINE: requesting English TTS from Render...");
    speakText(String(event.text));
  } else {
    Serial.println("MEDICINE: TTS skipped because home Wi-Fi did not reconnect");
  }
  voiceBusy=false;
  return true;
}


//QUESTION AND ANSWER
//After activation, record a question, send it to the server and present the answer
void handleQuestion() {
  queueScreenEvent(EVENT_LISTEN, "");

  vTaskDelay(pdMS_TO_TICKS(350));

  Serial.println(
    "Ask your question now. Waiting up to 8 seconds..."
  );

  if (!startMicrophone()) {
    Serial.println("Cannot start question recording");
    queueScreenEvent(EVENT_DONE, "");
    return;
  }
  bool questionStarted = waitForSpeech(
    questionWaitMs,
    false
  );
  size_t wavSize = 0;
  bool questionRecorded =
    questionStarted &&
    recordAudio(questionSamples, wavSize, false);

  stopMicrophone();

  if (!questionRecorded) {
    Serial.println("Question was not recorded");
    queueScreenEvent(EVENT_DONE, "");
    return;
  }
  queueScreenEvent(EVENT_PROCESSING, "");
  {
    JsonDocument result;
    //Read the recognized question and generated answer, send text to display and request speech
    if (postAudio("/question", wavSize, result)) {
      String question = result["text"] | "";
      String answer = result["answer"] | "";

      Serial.print("QUESTION: ");
      Serial.println(question);

      Serial.print("ANSWER: ");
      Serial.println(answer);

      if (answer.length()) {
        queueScreenEvent(EVENT_ANSWER, answer);
         speakText(answer);
      } else {
        Serial.println("Server returned no answer text");
      }
    } else {
      Serial.println("Question request failed");
    }
  }

  queueScreenEvent(EVENT_DONE, "");
}

//VOICE TASK
//Separate FreeRTOS task for microphone sampling and I2S audio
void voiceTask(void* parameter) {
  speaker.setPins(speakerBclk, speakerLrc, speakerDin);
  speakerReady = speaker.begin(I2S_MODE_STD, speakerRate,
                               I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  Serial.println(speakerReady ? "I2S speaker READY" : "I2S speaker FAILED");
  if (speakerReady) testBeep();
  esp_timer_create_args_t timerSettings = {};
  timerSettings.callback = micTimerCallback;
  timerSettings.arg =
    (void*)xTaskGetCurrentTaskHandle();

  timerSettings.dispatch_method = ESP_TIMER_TASK;
  timerSettings.name = "robi_mic";

  if (
    esp_timer_create(
      &timerSettings,
      &micTimer
    ) != ESP_OK
  ) {
    Serial.println("Cannot create microphone timer");
    vTaskDelete(nullptr);
    return;
  }

  for (;;) {
    allowButton(false);
    voiceBusy = false;
    if (medicineVoiceQueue) {
      UBaseType_t pending = uxQueueMessagesWaiting(medicineVoiceQueue);
      if (pending > 0) {
        Serial.printf("MEDICINE: voice task sees %u queued alert(s)\n", (unsigned)pending);
      }
    }
    if (processMedicineVoice()) continue;
    if (!waitForWifi()) {processMedicineVoice();continue;}
    buttonActivated = false;
    if (!startMicrophone()) {
      Serial.println("Cannot start microphone");
      vTaskDelay(pdMS_TO_TICKS(2000));
      continue;
    }
    allowButton(true);
    Serial.println(
      "Ready. Say Robi or press the button."
    );

    bool soundDetected = waitForSpeech(0, true);

    size_t wavSize = 0;
    bool recorded = false;

    if (soundDetected && !buttonActivated) {
      recorded = recordAudio(
        wakeSamples,
        wavSize,
        true
      );
    }

    stopMicrophone();

    if(processMedicineVoice()) continue;

    //Catch any physical button press received at the end of the wake recording
    if (takeButtonRequest()) {
      buttonActivated = true;
    }

    allowButton(false);
    voiceBusy = true;

    bool activated = buttonActivated;

    //A button press skips wake-word recognition
    if (buttonActivated) {
      Serial.println("ROBI ACTIVATED BY BUTTON");
    } else {
      if (!recorded) {
        Serial.println("Wake recording failed");
        voiceBusy = false;
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }

      bool wakeRequestOk = false;

      {
        JsonDocument result;

        //Send wake recording to the server to check whether the user said "Robi"
        wakeRequestOk = postAudio(
          "/wake",
          wavSize,
          result
        );

        if (wakeRequestOk) {
          String recognized = result["text"] | "";

          Serial.print("Wake recording: ");
          Serial.println(recognized);

          activated = result["activated"] | false;
        }
      }
      if (medicineVoiceQueue && uxQueueMessagesWaiting(medicineVoiceQueue) > 0) {
        Serial.println("MEDICINE: /wake finished; processing pending alert");
        if (processMedicineVoice()) {
          Serial.println("MEDICINE: pending alert was handled after /wake");
          continue;
        }
      }

      if (!wakeRequestOk) {
        Serial.println(
          "Wake request failed. Wake word was NOT checked."
        );

        voiceBusy = false;
        vTaskDelay(pdMS_TO_TICKS(5000));
        continue;
      }

      if (!activated) {
        Serial.println("Robi was not detected");
        voiceBusy = false;
        vTaskDelay(pdMS_TO_TICKS(1500));
        continue;
      }

      Serial.println("ROBI ACTIVATED BY VOICE");
    }

    if (activated) {
      handleQuestion();
    }

    //Handle scheduled alerts before the dialogue cooldown
    if (medicineVoiceQueue && uxQueueMessagesWaiting(medicineVoiceQueue) > 0) {
      Serial.println("MEDICINE: handling queued alert after AI dialogue");
      if (processMedicineVoice()) continue;
    }

    vTaskDelay(pdMS_TO_TICKS(2000));
    voiceBusy = false;
  }
}

//HEART RATE AND OXYGEN SATURATION

void resetPulseMeasurement() {
  sampleCount = 0;

  heartRate = -1;
  oxygen = -1;

  heartRateValid = 0;
  oxygenValid = 0;
}
//Estimate pulse and SpO2 from the red and infrared signals using the library algorithm
void calculatePulse() {
  int32_t calculatedOxygen = -1;
  int32_t calculatedHeartRate = -1;

  int8_t calculatedOxygenValid = 0;
  int8_t calculatedHeartRateValid = 0;

  maxim_heart_rate_and_oxygen_saturation(
    irValues,
    pulseSamples,
    redValues,
    &calculatedOxygen,
    &calculatedOxygenValid,
    &calculatedHeartRate,
    &calculatedHeartRateValid
  );

  //Check the algorithm validity flags and the programmed value ranges
  heartRateValid =
    calculatedHeartRateValid &&
    calculatedHeartRate >= 30 &&
    calculatedHeartRate <= 220;

  oxygenValid =
    calculatedOxygenValid &&
    calculatedOxygen >= 0 &&
    calculatedOxygen <= 100;

  heartRate = heartRateValid
    ? calculatedHeartRate
    : -1;

  oxygen = oxygenValid
    ? calculatedOxygen
    : -1;

  for (
    int i = newSamplesPerCalculation;
    i < pulseSamples;
    i++
  ) {
    irValues[i - newSamplesPerCalculation] =
      irValues[i];

    redValues[i - newSamplesPerCalculation] =
      redValues[i];
  }
  sampleCount =
    pulseSamples - newSamplesPerCalculation;
}
void readPulseSensor() {
  if (!pulseWorks) {
    return;
  }
  pulseSensor.check();
  while (pulseSensor.available()) {
    uint32_t irValue = pulseSensor.getFIFOIR();
    uint32_t redValue = pulseSensor.getFIFORed();

    pulseSensor.nextSample();

    if (irValue < fingerThreshold) {
      fingerPresent = false;
      resetPulseMeasurement();
      continue;
    }

    if (!fingerPresent) {
      fingerPresent = true;
      resetPulseMeasurement();
    }

    irValues[sampleCount] = irValue;
    redValues[sampleCount] = redValue;

    sampleCount++;

    if (sampleCount >= pulseSamples) {
      calculatePulse();
    }
  }
}

//SENSOR RECOVERY
//Retry unavailable I2C sensors every ten seconds
void retryMissingSensors() {
  if (lightWorks && pulseWorks) return;

  const uint32_t now = millis();
  if (now - lastSensorRetryTime < sensorRetryIntervalMs) return;
  lastSensorRetryTime = now;

  if (!lightWorks) {
    lightWorks = lightSensor.begin(
      BH1750::CONTINUOUS_HIGH_RES_MODE,
      0x23,
      &Wire
    );
    Serial.println(lightWorks
      ? "BH1750 recovered"
      : "BH1750 still unavailable");
  }

  if (!pulseWorks) {
    pulseWorks = pulseSensor.begin(Wire, I2C_SPEED_STANDARD);
    if (pulseWorks) {
      pulseSensor.setup(60, 4, 2, 100, 411, 4096);
      pulseSensor.setPulseAmplitudeGreen(0);
      pulseSensor.clearFIFO();
      fingerPresent = false;
      resetPulseMeasurement();
      Serial.println("MAX30102 recovered");
    } else {
      Serial.println("MAX30102 still unavailable");
    }
  }
}

//ROOM SENSOR MEASUREMENTS
//Read temperature, humidity and light level every two seconds
void readClimateSensors() {
  if (millis() - lastClimateRead < 2000) {
    return;
  }
  lastClimateRead = millis();
  temperature = dht.readTemperature();
  humidity = dht.readHumidity();
  if (lightWorks) {
    float newLight = lightSensor.readLightLevel();

    light = isfinite(newLight) && newLight >= 0
      ? newLight
      : NAN;
  }
}

//SEND SENSOR VALUES TO DISPLAY
//Send the latest values over UART once per second using semicolon-separated messages
void sendData() {
  if (millis() - lastSendTime < 1000) {
    return;
  }

  lastSendTime = millis();

  if (isfinite(temperature) && isfinite(humidity)) {
    Serial2.printf(
      "CLIMATE;%.1f;%.1f\n",
      temperature,
      humidity
    );
  }

  if (isfinite(light)) {
    Serial2.printf("LIGHT;%.0f\n", light);
  }
  //Send -1 when pulse or SpO2 values are not currently valid
  int bpmToSend = -1;
  int oxygenToSend = -1;

  if (pulseWorks && fingerPresent) {
    if (heartRateValid) {
      bpmToSend = (int)heartRate;
    }

    if (oxygenValid) {
      oxygenToSend = (int)oxygen;
    }
  }

  Serial2.printf(
    "HEALTH;%d;%d\n",
    bpmToSend,
    oxygenToSend
  );
}

//UART HEARTBEA
//Send sensor status and available memory every three seconds
void sendHeartbeat() {
  if (millis() - lastHeartbeatTime < 3000) return;
  lastHeartbeatTime = millis();
  Serial2.printf("STATUS;%d;%d;%lu\n",
                 lightWorks ? 1 : 0,
                 pulseWorks ? 1 : 0,
                 (unsigned long)ESP.getFreeHeap());
}


//DISPLAY EVENT MESSAGES
//Send queued voice events over UART, split long answers
void sendScreenEvents() {
  static ScreenEvent event;

  static String answerToSend;
  static size_t answerPosition = 0;

  static bool sendingAnswer = false;
  static uint32_t lastChunkAt = 0;

  if (sendingAnswer) {
    if (millis() - lastChunkAt < 90) {
      return;
    }

    lastChunkAt = millis();

    if (answerPosition < answerToSend.length()) {
      size_t endPosition = answerPosition + 64;

      if (endPosition > answerToSend.length()) {
        endPosition = answerToSend.length();
      }

      Serial2.print("AI;PART;");

      Serial2.println(
        answerToSend.substring(
          answerPosition,
          endPosition
        )
      );

      answerPosition = endPosition;
    } else {
      Serial2.println("AI;END");

      answerToSend = "";
      sendingAnswer = false;
    }

    return;
  }

  if (
    xQueueReceive(
      screenQueue,
      &event,
      0
    ) != pdTRUE
  ) {
    return;
  }

  switch (event.type) {
    case EVENT_LISTEN:
      Serial2.println("WAKE;1");
      break;

    case EVENT_PROCESSING:
      Serial2.println("VOICE;PROCESSING");
      break;

    case EVENT_DONE:
      Serial2.println("VOICE;DONE");
      break;

    case EVENT_ANSWER:
      answerToSend = event.text;
      answerToSend.replace("\r", " ");
      answerToSend.replace("\n", " ");

      answerPosition = 0;
      sendingAnswer = true;
      lastChunkAt = millis();

      Serial2.println("AI;BEGIN");
      break;
  }
}

//USB TEST COMMANDS
//Forward supported test commands to the display and reject oversized input
void readCommands() {
  while (Serial.available() > 0) {
    char letter = (char)Serial.read();

    if (letter == '\n') {
      if (!commandOverflow) {
        commandBuffer.trim();

        if (
          commandBuffer == "WAKE;1" ||
          commandBuffer == "VOICE;PROCESSING" ||
          commandBuffer == "VOICE;DONE"
        ) {
          Serial2.println(commandBuffer);
        }
      }

      commandBuffer = "";
      commandOverflow = false;
    }
    else if (
      letter != '\r' &&
      !commandOverflow
    ) {
      if (commandBuffer.length() < 80) {
        commandBuffer += letter;
      } else {
        commandBuffer = "";
        commandOverflow = true;
      }
    }
  }
}

//SERIAL DIAGNOSTICS
//Print sensor values, connection status, voice state and button state every three seconds
void printStatus() {
  if (millis() - lastDebugTime < 3000) {
    return;
  }

  lastDebugTime = millis();

  if (robiTtsHttpPending) {
    Serial.printf("TTS_WAIT: /speech HTTPS POST has not returned after %lu s; WiFi=%d, free heap=%lu, max block=%lu\n",
                  (unsigned long)((millis() - robiTtsHttpStarted) / 1000UL),
                  (int)WiFi.status(),
                  (unsigned long)ESP.getFreeHeap(),
                  (unsigned long)ESP.getMaxAllocHeap());
  }

  Serial.println();
  Serial.println("===== SENSOR STATUS =====");

  Serial.printf(
    "DHT11: %.1f C, %.1f %%\n",
    temperature,
    humidity
  );
  Serial.printf("BH1750: %.1f lux\n", light);
  Serial.printf(
    "MAX30102: %s\n",
    pulseWorks ? "FOUND" : "NOT FOUND"
  );
  Serial.printf(
    "Finger: %s\n",
    fingerPresent ? "YES" : "NO"
  );
  Serial.printf(
    "BPM: %ld, SpO2: %ld\n",
    (long)heartRate,
    (long)oxygen
  );
  Serial.printf(
    "WiFi: %s\n",
    WiFi.status() == WL_CONNECTED
      ? "CONNECTED"
      : "DISCONNECTED"
  );
  Serial.printf(
    "Microphone difference: %d, activity: %d\n",
    (int)micDifference,
    (int)micActivity
  );
  Serial.printf(
    "Voice request: %s\n",
    voiceBusy ? "BUSY" : "WAITING"
  );
  Serial.printf(
    "Button: %s\n",
    digitalRead(buttonPin) == LOW
      ? "PRESSED"
      : "RELEASED"
  );

  Serial.println("=========================");
}


//DS3231 REAL-TIME CLOCK AND NTP
//Store time in UTC. Because the backup battery failed testing, a fresh NTP sync, is required after every boot before trusting the clock
RTC_DS3231 robiRtc;
bool rtcFound = false;
bool rtcTrusted = false;
bool rtcNtpRunning = false;
bool rtcNtpSucceeded = false;
bool rtcNtpAttempted = false;
uint32_t rtcLastAttempt = 0;
uint32_t rtcLastSync = 0;
uint32_t rtcLastProbe = 0;
uint32_t rtcLastSend = 0;
//The NTP callback shares a flag, all RTC I2C operations stay in the main loop
std::atomic<bool> rtcNtpReceived(false);
const uint32_t rtcRetryMs = 300000UL;
const uint32_t rtcSyncMs = 86400000UL;
const uint32_t rtcNtpTimeoutMs = 20000UL;
//Mark the time response as received if its timestamp is valid
void robiNtpCallback(struct timeval* tv) {
  if (tv && tv->tv_sec >= 1700000000LL && tv->tv_sec <= 4102444799LL)
    rtcNtpReceived.store(true);
}

bool robiRtcProbe() {
  Wire.beginTransmission(0x68);
  return Wire.endTransmission() == 0;
}
//Initialize the RTC and wait for valid internet time
void robiRtcInit() {
  rtcFound = robiRtc.begin(&Wire);
  rtcTrusted = false;
  Serial.println(rtcFound ? "RTC: DS3231 FOUND; waiting for NTP" : "RTC: DS3231 NOT FOUND");
  Serial2.println("RTC;INVALID");
  sntp_set_time_sync_notification_cb(robiNtpCallback);
}
//Synchronize the clock, retry failed attempts and send the current time to the display
void robiRtcTick() {
  const uint32_t ms = millis();
  if (!rtcFound && ms - rtcLastProbe >= 10000UL) {
    rtcLastProbe = ms;
    rtcFound = robiRtc.begin(&Wire);
    if (rtcFound) {
      rtcNtpAttempted = false;
      rtcNtpSucceeded = false;
      Serial.println("RTC: DS3231 recovered");
    }
  }
  if (rtcNtpRunning && rtcNtpReceived.exchange(false)) {
    const time_t utc = time(nullptr);
    esp_sntp_stop();
    rtcNtpRunning = false;
    if (rtcFound && robiRtcProbe() && utc >= 1700000000LL && utc <= 4102444799LL) {
      //Save UTC to DS3231 and check that the written time is correct
      robiRtc.adjust(DateTime((uint32_t)utc));
      DateTime check = robiRtc.now();
      if (robiRtcProbe() && check.isValid() && !robiRtc.lostPower() &&
          llabs((long long)check.unixtime() - (long long)utc) <= 2) {
        rtcTrusted = true;
        rtcNtpSucceeded = true;
        rtcLastSync = ms;
        Serial.println("RTC: NTP synchronized; UTC saved to DS3231");
      } else {
        rtcTrusted = false;
        rtcNtpSucceeded = false;
        Serial.println("RTC: write verification failed");
      }
    }
  }
  if (rtcNtpRunning && ms - rtcLastAttempt >= rtcNtpTimeoutMs) {
    esp_sntp_stop();
    rtcNtpRunning = false;
    rtcNtpSucceeded = false;
    Serial.println("RTC: NTP timeout; retry in 5 minutes");
  }
  //Retry after five minutes on failure; refresh a successful sync after 24 hours
  bool due = !rtcNtpAttempted || (rtcNtpSucceeded ?
      ms - rtcLastSync >= rtcSyncMs : ms - rtcLastAttempt >= rtcRetryMs);
  if (rtcFound && !rtcNtpRunning && due && WiFi.status() == WL_CONNECTED) {
    rtcNtpReceived.store(false);
    rtcNtpAttempted = true;
    rtcNtpRunning = true;
    rtcLastAttempt = ms;
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    Serial.println("RTC: requesting NTP (non-blocking)");
  }
  if (ms - rtcLastSend < 1000UL) return;
  rtcLastSend = ms;
  if (rtcFound && !robiRtcProbe()) {
    rtcFound = false;
    rtcTrusted = false;
    rtcNtpSucceeded = false;
    Serial.println("RTC: I2C disconnected");
  }
  //After synchronization, read the RTC even when internet is unavailable
  if (rtcFound && rtcTrusted) {
    DateTime utc = robiRtc.now();
    if (utc.isValid() && !robiRtc.lostPower() &&
        utc.unixtime() >= 1700000000UL && utc.unixtime() <= 4102444799UL) {
      Serial2.printf("RTC;EPOCH;%lu\n", (unsigned long)utc.unixtime());
      return;
    }
    rtcTrusted = false;
    rtcNtpSucceeded = false;
    Serial.println("RTC: time invalid");
  }
  Serial2.println("RTC;INVALID");
}


//SETUP
//Initialize the hardware, network, sensors and voice task once at startup
void setup() {
  Serial.begin(115200);
  Serial.printf("ROBI v4.7 RTC START, reset reason=%d\n", (int)esp_reset_reason());
  //Flash the reminder LED twice and create the medicine speech queue
  pinMode(medicineLedPin,OUTPUT);
  digitalWrite(medicineLedPin,LOW);
  Serial.println("LED GPIO16 startup test: TWO SHORT FLASHES");
  for (int i=0; i<2; ++i) {
    digitalWrite(medicineLedPin,HIGH);
    delay(250);
    digitalWrite(medicineLedPin,LOW);
    delay(250);
  }
  medicineVoiceQueue=xQueueCreate(4,sizeof(MedicineVoiceMessage));
  if(!medicineVoiceQueue) Serial.println("Medicine voice queue unavailable");
  commandBuffer.reserve(96);
  pinMode(buttonPin, INPUT_PULLUP);
  pinMode(micPin, INPUT);

  //Sensor TX GPIO17 -> display RX GPIO22 at 9600 baud
  Serial2.begin(9600, SERIAL_8N1, -1, txPin);
  //Load saved Wi-Fi settings and start the pairing HTTP server
  wifiStore.begin("robi_wifi", false);
  wifiSavedSSID = wifiStore.getString("ssid", "");
  wifiSavedPassword = wifiStore.getString("pass", "");
  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);
  sensorStartAP();
  robiProvisionServer.on("/robi/provision", HTTP_POST, robiHandleProvision);
  robiProvisionServer.on("/robi/clear", HTTP_POST, robiHandleClear);
  robiProvisionServer.on("/robi/alert", HTTP_POST, robiHandleMedicineAlert);
  robiProvisionServer.on("/robi/alert-ack", HTTP_POST, robiHandleMedicineAck);
  robiProvisionServer.begin();
  sensorStaLastTry = millis() - 40000UL;

  analogReadResolution(12);
  analogSetPinAttenuation(micPin, ADC_11db);

  dht.begin();
  //Wait for the 3.3 V rail and external sensors to settle before starting I2C
  delay(800);
  Wire.begin(sdaPin, sclPin);
  Wire.setClock(100000);
  robiRtcInit();

  delay(300);

  lightWorks = lightSensor.begin(
    BH1750::CONTINUOUS_HIGH_RES_MODE,
    0x23,
    &Wire
  );
  pulseWorks = pulseSensor.begin(
    Wire,
    I2C_SPEED_STANDARD
  );
  if (pulseWorks) {
    pulseSensor.setup(
      60,
      4,
      2,
      100,
      411,
      4096
    );

    pulseSensor.setPulseAmplitudeGreen(0);
    pulseSensor.clearFIFO();
  }

  resetPulseMeasurement();
  Serial.printf(
    "BH1750: %s\n",
    lightWorks ? "READY" : "NOT FOUND"
  );

  Serial.printf(
    "MAX30102: %s\n",
    pulseWorks ? "READY" : "NOT FOUND"
  );
  //Enable voice only if the device token is configured
  bool settingsReady =
    strcmp(robotToken, "YOUR_ROBI_TOKEN_AT_LEAST_24_CHARACTERS") != 0 &&
    strlen(robotToken) >= 24;

  if (!settingsReady) {
    Serial.println("Set ROBI_TOKEN in the sketch to enable voice; Wi-Fi settings still work.");
    return;
  }
  //Allocate a shared WAV buffer and a short display event queue
  wavBuffer = (uint8_t*)malloc(
    44 + max(wakeSamples, questionSamples) * sizeof(int16_t)
  );

  screenQueue = xQueueCreate(
    2,
    sizeof(ScreenEvent)
  );

  //If voice memory allocation fails, leave local sensor functions active
  if (!wavBuffer || !screenQueue) {
    Serial.println(
      "Not enough memory for voice. Sensors remain active."
    );

    if (wavBuffer) {
      free(wavBuffer);
      wavBuffer = nullptr;
    }

    if (screenQueue) {
      vQueueDelete(screenQueue);
      screenQueue = nullptr;
    }

    return;
  }
  //Start the voice task on core 0, separate from the main sensor loop
  BaseType_t created = xTaskCreatePinnedToCore(
    voiceTask,
    "RobiVoice",
    16384,
    nullptr,
    3,
    nullptr,
    0
  );
  if (created != pdPASS) {
    Serial.println(
      "Cannot create voice task. Sensors remain active."
    );
    free(wavBuffer);
    wavBuffer = nullptr;

    vQueueDelete(screenQueue);
    screenQueue = nullptr;
    return;
  }
  Serial.println("SENSOR ESP32 READY");
  Serial.println("Physical activation button: GPIO4 -> GND");
}

//MAIN LOOP
//Keep networking, clock, LED, sensors, button and display communication active
void loop() {
  sensorWifiTick();
  robiRtcTick();
  medicineLedTick();
  updateButton();

  readPulseSensor();
  readCommands();

  if (screenQueue) {
    sendScreenEvents();
  }

  retryMissingSensors();
  readClimateSensors();
  readPulseSensor();

  //Send readings and periodic status information to the display and USB monitor
  sendData();
  sendHeartbeat();
  printStatus();

  delay(1);
}