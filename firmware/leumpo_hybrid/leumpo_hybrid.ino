/*********
    ESP32 FSM Light Control System - Hybrid Firebase/MQTT
    - NTP time sync with auto lamp control
    - Firebase Firestore for status publishing and system mode control
    - MQTT for light toggle command and relay status feedback
    - Physical button control (manual override)
    - Light and power monitoring with FSM logic
    - FSM States: S0=Normal, S1=Redup, S2=Berkedip, S3=Rusak
  *********/

// --- Pustaka yang Diperlukan ---
#include <WiFi.h>          // Untuk koneksi WiFi
#include <time.h>          // Untuk sinkronisasi waktu NTP
#include <PubSubClient.h>  // Untuk komunikasi MQTT
#include <HTTPClient.h>    // Untuk komunikasi HTTP (Firebase)
#include <ArduinoJson.h>   // Untuk parsing JSON (Firebase)
#include <WiFiClientSecure.h> // Untuk koneksi HTTPS (Firebase)

// --- Kredensial WiFi ---
const char* ssid = "ISI_SSID_WIFI";
const char* password = "ISI_PASSWORD_WIFI";

// --- Konfigurasi Firebase ---
const char* firebase_project_id = "ISI_FIREBASE_PROJECT_ID";
const char* firebase_api_key = "ISI_FIREBASE_API_KEY";
const char* device_id = "light_001"; // ID unik untuk perangkat ini

// URL Firebase (otomatis dibuat)
String firestore_base_url = "https://firestore.googleapis.com/v1/projects/" + String(firebase_project_id);
String device_doc_url = firestore_base_url + "/databases/(default)/documents/devices/" + String(device_id);
String command_doc_url = firestore_base_url + "/databases/(default)/documents/commands/" + String(device_id) + "_cmd"; // Untuk perintah mode sistem
String history_collection_url = device_doc_url + "/status_history";

// --- Konfigurasi MQTT ---
const char* mqtt_server = "broker.emqx.io";
const int mqtt_port = 1883;
const char* mqtt_client_id = "ESP32_LightController"; // ID unik klien MQTT
const char* mqtt_topic_command = "esp32/light/command";      // Topik untuk menerima perintah toggle dari dashboard
const char* mqtt_topic_relay = "esp32/light/relay";          // Topik untuk mempublikasikan status relay ke dashboard
const char* mqtt_topic_mode = "esp32/system/mode";           // Topik untuk mempublikasikan mode sistem (AUTO/MANUAL)
const char* mqtt_topic_brightness = "esp32/light/brightness"; // Topik untuk mempublikasikan kecerahan cahaya
const char* mqtt_topic_power = "esp32/power/status";         // Topik untuk mempublikasikan status daya AC


// --- Definisi Pin ESP32 ---
const int relay = 26;        // Pin untuk mengontrol relay (lampu)
const int button = 4;        // Pin untuk tombol fisik
const int ldrPin = 32;       // Pin untuk LDR (sensor cahaya)
#define ZMPT101B_PIN 36      // Pin untuk sensor tegangan AC

// --- Konfigurasi ZMPT101B (Sensor Tegangan) ---
#define VREF 3.3             // Tegangan referensi ADC ESP32
#define ADC_RESOLUTION 4096  // Resolusi ADC ESP32 (12-bit)
#define SAMPLES 1000         // Jumlah sampel untuk pengukuran tegangan
#define OFFSET_VOLTAGE 2.15  // Offset tegangan AC (perlu kalibrasi)
#define NOISE_THRESHOLD 0.15 // Ambang batas noise untuk deteksi tegangan
#define CALIBRATION_FACTOR 140 // Faktor kalibrasi untuk tegangan (perlu kalibrasi)

// --- State Machine Lampu (FSM States) ---
enum LampState {
  S0_NORMAL,     // Kondisi normal (lampu berfungsi baik)
  S1_REDUP,      // Kondisi lampu redup (cahaya lemah)
  S2_BERKEDIP,   // Kondisi lampu berkedip (perlu perbaikan)
  S3_RUSAK       // Kondisi lampu rusak (tidak berfungsi normal)
};

// --- Mode Sistem ---
enum SystemMode {
  MODE_AUTO,     // Kontrol otomatis berdasarkan waktu NTP dan LDR
  MODE_MANUAL    // Kontrol manual via tombol fisik atau dashboard
};

// --- Objek Klien ---
WiFiClient espClient;          // Klien WiFi untuk MQTT
PubSubClient mqttClient(espClient); // Klien MQTT
WiFiClientSecure secureClient; // Klien HTTPS untuk Firebase
HTTPClient https;              // Klien HTTP untuk Firebase

// --- Variabel Sistem ---
SystemMode currentMode = MODE_AUTO;    // Mode sistem saat ini
SystemMode lastMode = MODE_AUTO;       // Mode sistem sebelumnya
LampState currentState = S0_NORMAL;    // State FSM lampu saat ini
LampState lastState = S0_NORMAL;       // State FSM lampu sebelumnya
unsigned long lastStateChange = 0;     // Waktu terakhir perubahan state FSM
const unsigned long stateDebounceTime = 5000; // Debounce waktu untuk perubahan state FSM (5 detik)

// --- Variabel Relay & Tombol ---
bool relayState = false;            // Status ON/OFF relay lampu (true=ON, false=OFF)
bool lastRelayState = false;        // Status relay sebelumnya
bool autoRelayState = false;        // Status relay yang diharapkan dalam mode AUTO
bool lastButtonState = HIGH;        // Status tombol sebelumnya
bool currentButtonState = HIGH;     // Status tombol saat ini
unsigned long lastDebounceTime = 0; // Waktu terakhir debounce tombol
unsigned long debounceDelay = 50;   // Delay debounce tombol (50 ms)

// --- Variabel LDR ---
unsigned long lastLdrRead = 0;     // Waktu terakhir pembacaan LDR
unsigned long ldrReadInterval = 100; // Interval pembacaan LDR (100 ms)
float lastDisplayedLight = -1;     // Nilai cahaya terakhir yang ditampilkan di serial
float currentBrightness = 0;       // Persentase kecerahan cahaya saat ini
float lastBrightness = -1;         // Persentase kecerahan cahaya sebelumnya

// --- Variabel Deteksi Kedip (Flicker) ---
int flickerCount = 0;              // Penghitung perubahan cahaya cepat
unsigned long flickerStartTime = 0; // Waktu mulai deteksi kedip
float lastLightValue = 0;          // Nilai cahaya terakhir untuk deteksi kedip
bool isFlickering = false;         // Status apakah lampu sedang berkedip
bool lastFlickerState = false;     // *** FIX: Deklarasi variabel ini ***
unsigned long lastFlickerCheck = 0; // Waktu terakhir pengecekan kedip
const int flickerThreshold = 3;    // Ambang batas jumlah perubahan untuk deteksi kedip
const unsigned long flickerTimeWindow = 2000; // Jendela waktu untuk deteksi kedip (2 detik)
const float lightChangeThreshold = 10.0; // Ambang batas perubahan cahaya untuk dianggap kedip

// --- Variabel Pengukuran Tegangan ---
unsigned long lastVoltageRead = 0;      // Waktu terakhir pembacaan tegangan
unsigned long voltageReadInterval = 3000; // Interval pembacaan tegangan (3 detik)
bool acPowerAvailable = false;          // Status ketersediaan daya AC
bool lastAcPowerStatus = false;         // Status ketersediaan daya AC sebelumnya

// --- Variabel Waktu (NTP) ---
unsigned long lastTimeCheck = 0;       // Waktu terakhir pengecekan NTP
unsigned long timeCheckInterval = 30000; // Interval pengecekan waktu NTP (30 detik)
String currentTimeOfDay = "";          // "SIANG" atau "MALAM"
String lastTimeOfDay = "";             // Waktu siang/malam sebelumnya
bool wifiConnected = false;            // Status koneksi WiFi
bool ntpInitialized = false;           // Status inisialisasi NTP
unsigned long lastAutoControl = 0;     // Waktu terakhir kontrol otomatis
unsigned long autoControlInterval = 60000; // Interval kontrol otomatis (1 menit)

// --- Variabel Firebase (Optimasi) ---
unsigned long lastCommandCheck = 0;     // Waktu terakhir pengecekan perintah Firebase
unsigned long commandCheckInterval = 5000; // Interval pengecekan perintah Firebase (5 detik)
bool firebaseConnected = false;         // Status koneksi Firebase
bool firebaseInitialized = false;       // Penanda jika pesan koneksi Firebase pertama sudah ditampilkan
String lastFirebaseStatus = "";         // Status FSM terakhir yang dikirim ke Firebase
String lastFirebaseDescription = "";    // Deskripsi FSM terakhir yang dikirim ke Firebase

// --- Variabel Status Perubahan (untuk Firebase) ---
bool statusChanged = false; // Flag untuk menandakan ada perubahan status yang perlu dikirim ke Firebase
bool forceUpdate = false;   // Flag untuk memaksa update Firebase (misal saat startup)

// --- Variabel MQTT ---
unsigned long lastMqttReconnect = 0;    // Waktu terakhir upaya koneksi ulang MQTT
unsigned long mqttReconnectInterval = 5000; // Interval upaya koneksi ulang MQTT (5 detik)

// --- Konfigurasi NTP ---
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 7 * 3600; // GMT+7 untuk WIB (Indonesia Barat)
const int daylightOffset_sec = 0;    // Tidak ada Daylight Saving Time di Indonesia

// --- Pesan Deskripsi FSM ---
const char* fsmDescriptions[8] = {
  "lampu hidup di siang hari, boros",                    // 0: Siang + Terang (Rusak)
  "lampu hidup redup di siang hari, boros",              // 1: Siang + Redup (Rusak)
  "lampu mati di siang hari, normal",                    // 2: Siang + Gelap (Normal)
  "lampu hidup berkedip di siang hari, aneh",            // 3: Siang + Berkedip (Berkedip)
  "lampu hidup di malam hari, normal",                   // 4: Malam + Terang (Normal)
  "lampu hidup redup di malam hari, cahaya lemah",       // 5: Malam + Redup (Redup)
  "lampu mati di malam hari, lampu rusak",               // 6: Malam + Gelap (Rusak)
  "lampu hidup berkedip di malam hari, perlu perbaikan"  // 7: Malam + Berkedip (Berkedip)
};

// --- Deklarasi Fungsi (agar bisa dipanggil sebelum didefinisikan) ---
void setupWiFi();
void initializeNTP();
String getCurrentTimeFromNTP();
void displayCurrentTime();
void checkTimeOfDay();
void handleButton();
void toggleRelay();
void readLDR();
void detectFlicker(float currentLight);
void measureVoltage();
void updateAutoLampControl();
void updateFSM();
LampState calculateFSMState();
String getStateString(LampState state);
String getFSMDescription();
void checkStatusChanges();

// Firebase-related functions
String getCurrentTimestamp();
// *** FIX: Hapus default argument dari deklarasi fungsi ***
bool sendFirebaseRequest(String url, String method, String payload);
void updateFirebaseStatus();
void addStatusHistory(String status, String description, String timestamp);
void checkFirebaseCommands();
void setAutoMode();
void setManualMode();

// MQTT-related functions
void setupMQTT();
void connectMQTT();
void reconnectMQTT();
void mqttCallback(char* topic, byte* payload, unsigned int length);
void handleMqttCommand(String command);
void publishRelayStatus();
void publishModeStatus();
void publishLightBrightness(float brightness);
void publishPowerStatus(bool powerAvailable);


// --- FUNGSI SETUP ---
void setup() {
  Serial.begin(115200);

  // Setup pin GPIO
  pinMode(relay, OUTPUT);
  pinMode(button, INPUT_PULLUP);

  // Set relay ke posisi OFF awal (HIGH untuk relay active-low)
  digitalWrite(relay, HIGH);
  relayState = false;

  // Setup ADC untuk LDR dan ZMPT101B
  analogSetAttenuation(ADC_11db); // Atur atenuasi ADC ke 11dB (rentang 0-3.3V)

  Serial.println("ESP32 FSM Light Control System - Hybrid Starting...");
  Serial.println("--------------------------------------------------");
  Serial.print("Device ID: "); Serial.println(device_id);
  Serial.println("Firebase: Status & Mode Control");
  Serial.println("MQTT: Light Toggle Command & Relay Status Feedback");
  Serial.println("--------------------------------------------------");


  // 1. Setup WiFi
  Serial.println("\n[WiFi] Connecting to WiFi...");
  setupWiFi();

  delay(2000); // Beri waktu untuk koneksi WiFi

  // 2. Setup MQTT (jika WiFi terhubung)
  if (wifiConnected) {
    Serial.println("\n[MQTT] Setting up MQTT...");
    setupMQTT();
    connectMQTT(); // Coba koneksi MQTT pertama kali
  }

  // 3. Inisialisasi NTP (jika WiFi terhubung)
  if (wifiConnected) {
    Serial.println("\n[NTP] Initializing NTP...");
    initializeNTP();
    displayCurrentTime(); // Tampilkan waktu saat ini setelah sinkronisasi NTP
  }

  Serial.println("\n[System] System Ready!");
  checkTimeOfDay(); // Perbarui currentTimeOfDay secara awal

  // Paksa update status awal ke Firebase dan publish relay status ke MQTT
  forceUpdate = true;
  updateFirebaseStatus();
  publishRelayStatus(); // Pastikan status relay awal dipublikasikan ke MQTT juga
}

// --- FUNGSI LOOP ---
void loop() {
  // Pastikan WiFi tetap terhubung
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Reconnecting WiFi...");
    setupWiFi(); // Coba sambungkan kembali WiFi
    if (!wifiConnected) {
        delay(5000); // Tunggu sebentar sebelum mencoba lagi jika gagal
        return; // Jika gagal, keluar dari loop agar tidak ada operasi yang gagal
    }
    // Setelah WiFi terhubung kembali, coba sambungkan ulang MQTT dan NTP
    if (!mqttClient.connected()) connectMQTT();
    if (!ntpInitialized) initializeNTP();
  }

  // Handle tombol fisik
  handleButton();

  // Baca sensor LDR dan deteksi kedip
  readLDR();

  // Ukur tegangan AC
  measureVoltage();

  // Perbarui waktu siang/malam dari NTP
  checkTimeOfDay();

  // Kontrol lampu otomatis (hanya di mode AUTO)
  if (currentMode == MODE_AUTO) {
    updateAutoLampControl();
  }

  // Perbarui Finite State Machine (FSM)
  updateFSM();

  // Cek apakah ada perubahan status yang perlu dikirim ke Firebase
  checkStatusChanges();

  // Handle Komunikasi Firebase
  updateFirebaseStatus(); // Kirim status ke Firebase jika ada perubahan
  checkFirebaseCommands(); // Cek perintah dari Firebase (untuk setMode)

  // Handle Komunikasi MQTT (untuk toggle dan status relay)
  if (!mqttClient.connected()) {
    reconnectMQTT(); // Jika MQTT terputus, coba sambungkan kembali
  } else {
    mqttClient.loop(); // Proses pesan MQTT masuk dan jaga koneksi
  }

  delay(10); // Memberi sedikit delay untuk stabilitas
}

// --- IMPLEMENTASI FUNGSI ---

// --- FUNGSI WIFI ---
void setupWiFi() {
  WiFi.begin(ssid, password);
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    wifiConnected = true;
    Serial.println("\n[WiFi] Connected! IP: " + WiFi.localIP().toString());
  } else {
    wifiConnected = false;
    Serial.println("\n[WiFi] Connection Failed!");
  }
}

// --- FUNGSI NTP ---
void initializeNTP() {
  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
  struct tm timeinfo;
  int attempts = 0;
  while (!getLocalTime(&timeinfo) && attempts < 10) {
    Serial.print(".");
    delay(1000);
    attempts++;
  }

  if (getLocalTime(&timeinfo)) {
    ntpInitialized = true;
    Serial.println(" NTP synchronized!");
  } else {
    Serial.println(" NTP failed. Time will not be used for auto control.");
  }
}

String getCurrentTimeFromNTP() {
  if (!ntpInitialized) return "";
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return "";
  }
  char timeString[20];
  strftime(timeString, sizeof(timeString), "%H:%M:%S", &timeinfo);
  int hour = timeinfo.tm_hour;
  String timeOfDay = (hour >= 6 && hour < 18) ? "SIANG" : "MALAM";
  return String(timeString) + "|" + timeOfDay;
}

void displayCurrentTime() {
  String ntpTime = getCurrentTimeFromNTP();
  if (ntpTime != "") {
    int separatorPos = ntpTime.indexOf('|');
    String timeStr = ntpTime.substring(0, separatorPos);
    String dayNight = ntpTime.substring(separatorPos + 1);
    Serial.print("Current time: " + timeStr + " - " + dayNight);
    Serial.println(" (from NTP)");
    currentTimeOfDay = dayNight;
  } else {
    Serial.println("Cannot get time from NTP for display.");
  }
}

void checkTimeOfDay() {
  if (!wifiConnected || !ntpInitialized || (millis() - lastTimeCheck < timeCheckInterval)) {
    return;
  }
  String ntpTime = getCurrentTimeFromNTP();
  if (ntpTime != "") {
    int separatorPos = ntpTime.indexOf('|');
    String dayNight = ntpTime.substring(separatorPos + 1);
    if (dayNight != currentTimeOfDay) {
      Serial.println("[Time] Time status changed: " + dayNight);
      currentTimeOfDay = dayNight;
      statusChanged = true; // Tandai perubahan untuk Firebase
    }
  }
  lastTimeCheck = millis();
}

// --- FUNGSI KONTROL LAMPU ---
void updateAutoLampControl() {
  // Hanya jalankan jika mode AUTO dan sudah melewati interval
  if (currentMode != MODE_AUTO || (millis() - lastAutoControl < autoControlInterval)) {
    return;
  }

  bool shouldChange = false;
  if (currentTimeOfDay == "SIANG") {
    autoRelayState = false; // Lampu seharusnya OFF di siang hari
    if (relayState != autoRelayState) {
      relayState = autoRelayState;
      digitalWrite(relay, relayState ? LOW : HIGH); // LOW = ON, HIGH = OFF untuk relay active-low
      Serial.println("[Auto Control] Lamp turned OFF (Day time)");
      shouldChange = true;
    }
  } else if (currentTimeOfDay == "MALAM") {
    autoRelayState = true; // Lampu seharusnya ON di malam hari
    if (relayState != autoRelayState) {
      relayState = autoRelayState;
      digitalWrite(relay, relayState ? LOW : HIGH);
      Serial.println("[Auto Control] Lamp turned ON (Night time)");
      shouldChange = true;
    }
  }

  if (shouldChange) {
    statusChanged = true; // Tandai perubahan untuk Firebase
    publishRelayStatus(); // Publikasikan status relay yang baru ke MQTT
  }
  lastAutoControl = millis();
}

void handleButton() {
  int reading = digitalRead(button);
  if (reading != lastButtonState) {
    lastDebounceTime = millis();
  }
  if ((millis() - lastDebounceTime) > debounceDelay) {
    if (reading != currentButtonState) {
      currentButtonState = reading;
      if (currentButtonState == LOW) { // Tombol ditekan (pulled down)
        setManualMode(); // Pindah ke mode manual
        toggleRelay();   // Toggle lampu
      }
    }
  }
  lastButtonState = reading;
}

void toggleRelay() {
  relayState = !relayState; // Balik status relay

  if (relayState) {
    digitalWrite(relay, LOW);  // Hidupkan lampu (relay active-low)
    Serial.println("[Relay] RELAY ON - Button/Manual control");
  } else {
    digitalWrite(relay, HIGH); // Matikan lampu
    Serial.println("[Relay] RELAY OFF - Button/Manual control");
  }
  statusChanged = true;      // Tandai perubahan untuk Firebase
  publishRelayStatus();      // Publikasikan status relay yang baru ke MQTT
}

// --- FUNGSI SENSOR ---
void readLDR() {
  if (millis() - lastLdrRead >= ldrReadInterval) {
    int ldrValue = analogRead(ldrPin);
    int invertedValue = 4095 - ldrValue; // Semakin tinggi nilai LDR (maks 4095) semakin terang
    float lightPercentage = (invertedValue / 4095.0) * 100; // Persentase kecerahan

    currentBrightness = lightPercentage; // Simpan nilai kecerahan saat ini

    detectFlicker(lightPercentage); // Deteksi kedip berdasarkan nilai LDR

    // Tampilkan di Serial jika ada perubahan signifikan
    if (abs(lightPercentage - lastDisplayedLight) > 10.0) { // Ambang batas perubahan 10%
      Serial.print("[LDR] Light: ");
      Serial.print(lightPercentage, 1);
      Serial.print("% - Time: ");
      Serial.print(currentTimeOfDay);
      Serial.print(" - FSM: ");
      Serial.println(getStateString(currentState));
      lastDisplayedLight = lightPercentage;
      statusChanged = true; // Tandai perubahan untuk Firebase
      publishLightBrightness(lightPercentage); // Publish juga ke MQTT
    }
    lastLdrRead = millis();
  }
}

void detectFlicker(float currentLight) {
  if (flickerStartTime == 0) {
    flickerStartTime = millis();
    lastLightValue = currentLight;
    return;
  }
  float lightChange = abs(currentLight - lastLightValue);
  if (lightChange >= lightChangeThreshold) {
    flickerCount++;
    lastLightValue = currentLight;
    if (flickerCount == 1) { // Mulai hitung window waktu saat flicker pertama terdeteksi
      flickerStartTime = millis();
    }
  }
  if (millis() - lastFlickerCheck >= 50) { // Cek setiap 50ms
    unsigned long currentTime = millis();
    if (currentTime - flickerStartTime >= flickerTimeWindow) {
      bool wasFlickering = isFlickering;
      if (flickerCount >= flickerThreshold) {
        if (!isFlickering) {
          Serial.println("[Flicker] FLICKER DETECTED!");
          statusChanged = true; // Tandai perubahan untuk Firebase
        }
        isFlickering = true;
      } else {
        if (isFlickering) {
          Serial.println("[Flicker] FLICKER STOPPED");
          statusChanged = true; // Tandai perubahan untuk Firebase
        }
        isFlickering = false;
      }
      flickerCount = 0; // Reset hitungan
      flickerStartTime = currentTime; // Reset waktu mulai
    }
    lastFlickerCheck = currentTime;
  }
}

void measureVoltage() {
  if (millis() - lastVoltageRead >= voltageReadInterval) {
    float minVolt = VREF, maxVolt = 0;
    float sumSquare = 0;
    for(int i = 0; i < SAMPLES; i++) {
      int adc = analogRead(ZMPT101B_PIN);
      float volt = (adc * VREF) / ADC_RESOLUTION;
      if(volt < minVolt) minVolt = volt;
      if(volt > maxVolt) maxVolt = volt;
      float adjustedVolt = volt - OFFSET_VOLTAGE;
      sumSquare += adjustedVolt * adjustedVolt;
      delayMicroseconds(50); // Jeda antar sampel
    }
    float rmsVolt = sqrt(sumSquare / SAMPLES);
    // float actualAcVoltage = rmsVolt * CALIBRATION_FACTOR; // Jika perlu nilai AC sebenarnya

    bool currentAcStatus = (rmsVolt >= NOISE_THRESHOLD); // Deteksi apakah ada sinyal AC

    if (currentAcStatus != acPowerAvailable) { // Hanya update jika ada perubahan status
      Serial.print("[Power] AC Power: ");
      Serial.println(currentAcStatus ? "AVAILABLE" : "NOT AVAILABLE");
      statusChanged = true; // Tandai perubahan untuk Firebase
      publishPowerStatus(currentAcStatus); // Publish juga ke MQTT
    }
    acPowerAvailable = currentAcStatus;
    lastVoltageRead = millis();
  }
}

// --- FUNGSI FSM ---
void updateFSM() {
  LampState newState = calculateFSMState();

  if (newState != currentState) {
    if (millis() - lastStateChange > stateDebounceTime) {
      LampState previousState = currentState;
      currentState = newState;
      lastStateChange = millis();

      Serial.print("[FSM] State changed: ");
      Serial.print(getStateString(previousState));
      Serial.print(" -> ");
      Serial.println(getStateString(currentState));

      statusChanged = true; // Tandai perubahan untuk Firebase
    }
  }
}

LampState calculateFSMState() {
  // Prioritas 1: Deteksi Kedip
  if (isFlickering) {
    return S2_BERKEDIP; // Jika berkedip, langsung state BERKEDIP
  }

  // Tentukan kondisi cahaya berdasarkan kecerahan saat ini
  String lightCondition;
  if (currentBrightness > 50) {
    lightCondition = "TERANG";
  } else if (currentBrightness > 25) {
    lightCondition = "REDUP";
  } else {
    lightCondition = "GELAP";
  }

  // Logika FSM berdasarkan tabel (sesuai spesifikasi)
  if (currentTimeOfDay == "SIANG") {
    if (lightCondition == "TERANG") {
      return S3_RUSAK; // Row 1: Siang + Terang = Rusak (lampu hidup di siang hari)
    } else if (lightCondition == "REDUP") {
      return S3_RUSAK; // Row 2: Siang + Redup = Rusak (lampu hidup redup di siang hari)
    } else { // lightCondition == "GELAP"
      return S0_NORMAL; // Row 3: Siang + Gelap = Normal (lampu mati di siang hari)
    }
  } else if (currentTimeOfDay == "MALAM") {
    if (lightCondition == "TERANG") {
      return S0_NORMAL; // Row 5: Malam + Terang = Normal (lampu hidup di malam hari)
    } else if (lightCondition == "REDUP") {
      return S1_REDUP; // Row 6: Malam + Redup = Redup (cahaya lemah)
    } else { // lightCondition == "GELAP"
      return S3_RUSAK; // Row 7: Malam + Gelap = Rusak (lampu mati di malam hari)
    }
  }
  return S0_NORMAL; // Default jika kondisi tidak terpenuhi (fallback)
}

String getStateString(LampState state) {
  switch (state) {
    case S0_NORMAL: return "NORMAL";
    case S1_REDUP: return "REDUP";
    case S2_BERKEDIP: return "BERKEDIP";
    case S3_RUSAK: return "RUSAK";
    default: return "UNKNOWN";
  }
}

String getFSMDescription() {
  String lightCondition;
  if (currentBrightness > 50) {
    lightCondition = "TERANG";
  } else if (currentBrightness > 25) {
    lightCondition = "REDUP";
  } else {
    lightCondition = "GELAP";
  }

  int descIndex = 0;
  if (isFlickering) {
    descIndex = (currentTimeOfDay == "SIANG") ? 3 : 7; // Berkedip siang/malam
  } else {
    if (currentTimeOfDay == "SIANG") {
      if (lightCondition == "TERANG") descIndex = 0;
      else if (lightCondition == "REDUP") descIndex = 1;
      else descIndex = 2; // GELAP
    } else { // MALAM
      if (lightCondition == "TERANG") descIndex = 4;
      else if (lightCondition == "REDUP") descIndex = 5;
      else descIndex = 6; // GELAP
    }
  }
  return String(fsmDescriptions[descIndex]);
}

// --- FUNGSI PENGECEKAN PERUBAHAN STATUS ---
void checkStatusChanges() {
  // Cek apakah ada perubahan pada variabel-variabel kunci
  if (currentState != lastState ||
      currentMode != lastMode ||
      relayState != lastRelayState ||
      abs(currentBrightness - lastBrightness) > 5.0 || // Perubahan kecerahan > 5%
      currentTimeOfDay != lastTimeOfDay ||
      acPowerAvailable != lastAcPowerStatus ||
      isFlickering != lastFlickerState) { // Perubahan status kedip
    
    statusChanged = true; // Set flag untuk update Firebase

    // Perbarui nilai "last" untuk deteksi perubahan selanjutnya
    lastState = currentState;
    lastMode = currentMode;
    lastRelayState = relayState;
    lastBrightness = currentBrightness;
    lastTimeOfDay = currentTimeOfDay;
    lastAcPowerStatus = acPowerAvailable;
    lastFlickerState = isFlickering; // *** FIX: Perbarui lastFlickerState di sini ***
  }
}

// --- FUNGSI FIREBASE (Untuk Status & Kontrol Mode) ---
String getCurrentTimestamp() {
  if (!ntpInitialized) return "";
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return "";
  }
  // Format ISO 8601 untuk Firestore
  char timeString[30];
  strftime(timeString, sizeof(timeString), "%Y-%m-%dT%H:%M:%S.000Z", &timeinfo);
  return String(timeString);
}

// *** FIX: Hapus default argument dari definisi fungsi, hanya di deklarasi (prototype) ***
bool sendFirebaseRequest(String url, String method, String payload) {
  if (!wifiConnected) {
    Serial.println("[Firebase] WiFi not connected. Cannot send Firebase request.");
    return false;
  }

  secureClient.setInsecure(); // Gunakan untuk development, di produksi gunakan sertifikat yang tepat
  https.begin(secureClient, url + "?key=" + firebase_api_key);
  https.addHeader("Content-Type", "application/json");

  int httpResponseCode;
  if (method == "POST") {
    httpResponseCode = https.POST(payload);
  } else if (method == "PATCH") {
    httpResponseCode = https.PATCH(payload);
  } else if (method == "GET") {
    httpResponseCode = https.GET();
  } else if (method == "DELETE") {
    httpResponseCode = https.sendRequest("DELETE");
  }

  bool success = false;
  if (httpResponseCode > 0) {
    String response = https.getString();
    success = (httpResponseCode == 200 || httpResponseCode == 201);

    if (!success) { // Selalu tampilkan response detail untuk error
      Serial.print("[Firebase] ERROR Response (");
      Serial.print(httpResponseCode);
      Serial.print("): ");
      Serial.println(response);
    } else if (!firebaseInitialized || forceUpdate) { // Tampilkan juga untuk koneksi awal atau update paksa
      Serial.print("[Firebase] Success Response (");
      Serial.print(httpResponseCode);
      Serial.print("): ");
      // Mengambil substring untuk menghindari masalah dengan buffer serial yang kecil
      Serial.println(response.substring(0, min((int)response.length(), 200)));
    }
  } else {
    Serial.print("[Firebase] HTTP Request Error: ");
    Serial.println(httpResponseCode);
  }
  https.end();
  return success;
}

void updateFirebaseStatus() {
  // Hanya update jika ada perubahan atau dipaksa update (misal saat startup)
  if (!statusChanged && !forceUpdate) {
    return;
  }
  if (!wifiConnected) {
    Serial.println("[Firebase] WiFi not connected. Skipping Firebase update.");
    firebaseConnected = false;
    return;
  }

  // Dapatkan nilai-nilai status terbaru
  String stateStr = getStateString(currentState);
  String description = getFSMDescription();
  String modeStr = (currentMode == MODE_AUTO) ? "AUTO" : "MANUAL";
  String relayStatus = relayState ? "ON" : "OFF";
  String powerStatus = acPowerAvailable ? "AVAILABLE" : "NOT_AVAILABLE";
  String timestamp = getCurrentTimestamp();

  // Buat payload JSON
  DynamicJsonDocument doc(1024); // Ukuran buffer JSON
  doc["fields"]["currentStatus"]["stringValue"] = stateStr;
  doc["fields"]["brightness"]["doubleValue"] = currentBrightness;
  doc["fields"]["relayState"]["stringValue"] = relayStatus;
  doc["fields"]["systemMode"]["stringValue"] = modeStr;
  doc["fields"]["powerStatus"]["stringValue"] = powerStatus;
  doc["fields"]["description"]["stringValue"] = description;
  doc["fields"]["timestamp"]["timestampValue"] = timestamp;
  doc["fields"]["deviceId"]["stringValue"] = device_id;

  String payload;
  serializeJson(doc, payload);

  // Kirim permintaan PATCH untuk memperbarui dokumen perangkat
  if (sendFirebaseRequest(device_doc_url, "PATCH", payload)) {
    if (!firebaseInitialized) {
      Serial.println("[Firebase] Initial connection successful!");
      firebaseInitialized = true; // Tandai koneksi Firebase pertama berhasil
    }
    firebaseConnected = true;

    // Tambahkan ke riwayat jika FSM state atau deskripsi berubah
    if (stateStr != lastFirebaseStatus || description != lastFirebaseDescription) {
      addStatusHistory(stateStr, description, timestamp);
      lastFirebaseStatus = stateStr;
      lastFirebaseDescription = description;
    }
  } else {
    Serial.println("[Firebase] Failed to update Firebase status.");
    firebaseConnected = false;
  }

  statusChanged = false; // Reset flag
  forceUpdate = false;   // Reset force update
}

void addStatusHistory(String status, String description, String timestamp) {
  if (!wifiConnected) return;
  Serial.println("[Firebase] Logging history...");
  DynamicJsonDocument doc(512);
  doc["fields"]["status"]["stringValue"] = status;
  doc["fields"]["description"]["stringValue"] = description;
  doc["fields"]["timestamp"]["timestampValue"] = timestamp;
  doc["fields"]["deviceId"]["stringValue"] = device_id;

  String payload;
  serializeJson(doc, payload);

  if (sendFirebaseRequest(history_collection_url, "POST", payload)) {
    Serial.println("[Firebase] Status history logged successfully.");
  } else {
    Serial.println("[Firebase] Failed to log status history.");
  }
}

void checkFirebaseCommands() {
  if (!wifiConnected || (millis() - lastCommandCheck < commandCheckInterval)) {
    return;
  }
  Serial.println("[Firebase] Checking for commands...");
  https.begin(secureClient, command_doc_url + "?key=" + firebase_api_key);
  int httpResponseCode = https.GET();

  if (httpResponseCode == 200) {
    String response = https.getString();
    DynamicJsonDocument doc(1024);
    DeserializationError error = deserializeJson(doc, response);

    if (error) {
      Serial.print("[Firebase] deserializeJson() failed: ");
      Serial.println(error.c_str());
      return;
    }

    if (doc.containsKey("fields")) {
      bool commandExecuted = false;

      // Cek untuk perintah setMode (AUTO/MANUAL)
      if (doc["fields"].containsKey("setMode")) {
        String mode = doc["fields"]["setMode"]["stringValue"].as<String>();
        if (mode == "AUTO") {
          Serial.println("[Firebase Command] Executing set AUTO mode.");
          setAutoMode();
          commandExecuted = true;
        } else if (mode == "MANUAL") {
          Serial.println("[Firebase Command] Executing set MANUAL mode.");
          setManualMode();
          commandExecuted = true;
        }
      }

      // Hapus dokumen perintah setelah dieksekusi
      if (commandExecuted) {
        if (sendFirebaseRequest(command_doc_url, "DELETE")) {
          Serial.println("[Firebase Command] Command executed and deleted.");
        } else {
          Serial.println("[Firebase Command] Failed to delete command document.");
        }
      }
    } else {
      Serial.println("[Firebase Command] No 'fields' in command document, or empty.");
    }
  } else if (httpResponseCode != 404) { // 404 berarti dokumen tidak ditemukan, itu normal
    Serial.print("[Firebase Command] Command check error: ");
    Serial.println(httpResponseCode);
  } else {
    //Serial.println("[Firebase Command] No new commands (404)."); // Terlalu banyak log
  }
  https.end();
  lastCommandCheck = millis();
}

void setAutoMode() {
  if (currentMode != MODE_AUTO) {
    currentMode = MODE_AUTO;
    Serial.println("[Mode] Switched to AUTO mode.");
    statusChanged = true;      // Tandai perubahan untuk Firebase
    publishModeStatus();       // Publikasikan perubahan mode ke MQTT
    updateAutoLampControl();   // Terapkan kontrol otomatis segera
  }
}

void setManualMode() {
  if (currentMode != MODE_MANUAL) {
    currentMode = MODE_MANUAL;
    Serial.println("[Mode] Switched to MANUAL mode.");
    statusChanged = true;      // Tandai perubahan untuk Firebase
    publishModeStatus();       // Publikasikan perubahan mode ke MQTT
  }
}

// --- FUNGSI MQTT (Untuk Kontrol Toggle Lampu & Feedback Status Relay) ---
void setupMQTT() {
  mqttClient.setServer(mqtt_server, mqtt_port);
  mqttClient.setCallback(mqttCallback); // Set fungsi callback untuk pesan masuk
  Serial.print("[MQTT] Server: ");
  Serial.print(mqtt_server);
  Serial.print(":");
  Serial.println(mqtt_port);
}

void connectMQTT() {
  if (!mqttClient.connected()) {
    Serial.print("[MQTT] Connecting to broker...");
    if (mqttClient.connect(mqtt_client_id)) {
      Serial.println(" Connected!");
      // Subscribe ke topik perintah dari dashboard
      if (mqttClient.subscribe(mqtt_topic_command)) {
        Serial.println("[MQTT] Subscribed to command topic: " + String(mqtt_topic_command));
      } else {
        Serial.println("[MQTT] Failed to subscribe to command topic.");
      }
      // Subscribe ke topik relay status untuk menjaga sinkronisasi (jika ada publisher lain)
      if (mqttClient.subscribe(mqtt_topic_relay)) {
        Serial.println("[MQTT] Subscribed to relay status topic: " + String(mqtt_topic_relay));
      } else {
        Serial.println("[MQTT] Failed to subscribe to relay status topic.");
      }
    } else {
      Serial.print("[MQTT] Failed, rc=");
      Serial.println(mqttClient.state());
    }
  }
}

void reconnectMQTT() {
  // Hanya coba reconnect jika belum terhubung dan sudah melewati interval waktu
  if (!mqttClient.connected() && (millis() - lastMqttReconnect > mqttReconnectInterval)) {
    Serial.print("[MQTT] Reconnecting...");
    if (mqttClient.connect(mqtt_client_id)) {
      Serial.println(" Connected!");
      mqttClient.subscribe(mqtt_topic_command); // Re-subscribe setelah reconnect
      mqttClient.subscribe(mqtt_topic_relay);
    } else {
      Serial.print("[MQTT] Reconnect Failed, rc=");
      Serial.println(mqttClient.state());
    }
    lastMqttReconnect = millis(); // Perbarui waktu terakhir upaya reconnect
  }
}

// Callback untuk pesan MQTT yang masuk
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  Serial.print("[MQTT Rx] Topic: ");
  Serial.print(topic);
  Serial.print(" - Message: ");
  Serial.println(message);

  // Hanya handle perintah dari topik command
  if (String(topic) == mqtt_topic_command) {
    handleMqttCommand(message);
  }
  // Jika ada pesan status relay masuk dari sumber lain, kita bisa menggunakannya
  else if (String(topic) == mqtt_topic_relay) {
      bool incomingRelayState = (message == "ON");
      if (relayState != incomingRelayState) {
          relayState = incomingRelayState;
          digitalWrite(relay, relayState ? LOW : HIGH);
          Serial.println("[MQTT Rx] Relay state synced from MQTT topic: " + message);
          statusChanged = true; // Trigger Firebase update for sync
      }
  }
}

// Menangani perintah MQTT yang diterima (khusus untuk toggle lampu)
void handleMqttCommand(String command) {
  command.toLowerCase(); // Ubah ke huruf kecil
  command.trim();        // Hapus spasi di awal/akhir

  Serial.print("[MQTT Command] Processing: ");
  Serial.println(command);

  if (command == "hidupkan" || command == "on") {
    setManualMode(); // Pindah ke manual saat dikontrol via MQTT
    if (!relayState) { // Jika lampu mati, baru hidupkan
      relayState = true;
      digitalWrite(relay, LOW); // Hidupkan lampu (relay active-low)
      Serial.println("[MQTT Command] RELAY ON.");
      publishRelayStatus(); // Publikasikan status baru ke MQTT
      statusChanged = true; // Tandai perubahan untuk Firebase
    } else {
        Serial.println("[MQTT Command] Lamp already ON.");
    }
  } else if (command == "matikan" || command == "off") {
    setManualMode(); // Pindah ke manual saat dikontrol via MQTT
    if (relayState) { // Jika lampu hidup, baru matikan
      relayState = false;
      digitalWrite(relay, HIGH); // Matikan lampu
      Serial.println("[MQTT Command] RELAY OFF.");
      publishRelayStatus(); // Publikasikan status baru ke MQTT
      statusChanged = true; // Tandai perubahan untuk Firebase
    } else {
        Serial.println("[MQTT Command] Lamp already OFF.");
    }
  } else if (command == "toggle") {
    setManualMode(); // Pindah ke manual saat dikontrol via MQTT
    toggleRelay();   // Panggil fungsi toggle yang sudah ada
    Serial.println("[MQTT Command] Lamp toggled.");
  } else {
    Serial.println("[MQTT Command] Unknown command. Use 'on', 'off', or 'toggle'.");
  }
}

// Publikasikan status relay ke topik MQTT (setelah perubahan dari ESP32)
void publishRelayStatus() {
  if (!mqttClient.connected()) {
      Serial.println("[MQTT Tx] Not connected. Cannot publish relay status.");
      return;
  }
  String relayStatus = relayState ? "ON" : "OFF";
  mqttClient.publish(mqtt_topic_relay, relayStatus.c_str());
  Serial.println("[MQTT Tx] Published relay status: " + relayStatus);
}

// Publikasikan status mode ke topik MQTT (saat mode berubah)
void publishModeStatus() {
  if (!mqttClient.connected()) return;
  String modeStr = (currentMode == MODE_AUTO) ? "AUTO" : "MANUAL";
  mqttClient.publish(mqtt_topic_mode, modeStr.c_str());
  Serial.println("[MQTT Tx] Published mode: " + modeStr);
}

// Publikasikan kecerahan cahaya ke topik MQTT (saat ada perubahan signifikan)
void publishLightBrightness(float brightness) {
  if (!mqttClient.connected()) return;
  String brightnessStr = String(brightness, 1);
  mqttClient.publish(mqtt_topic_brightness, brightnessStr.c_str());
  //Serial.println("[MQTT Tx] Published brightness: " + brightnessStr + "%"); // Terlalu banyak log
}

// Publikasikan status daya AC ke topik MQTT (saat ada perubahan)
void publishPowerStatus(bool powerAvailable) {
  if (!mqttClient.connected()) return;
  String powerStatus = powerAvailable ? "AVAILABLE" : "NOT_AVAILABLE";
  mqttClient.publish(mqtt_topic_power, powerStatus.c_str());
  Serial.println("[MQTT Tx] Published power status: " + powerStatus);
}