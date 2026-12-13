# LEUMPO

Sistem pemantauan dan kontrol **Lampu Penerangan Jalan Umum (PJU)** berbasis IoT. Repo ini berisi dua bagian:

- **Dashboard web** (HTML + JavaScript) untuk memantau status lampu secara realtime dari Firebase Firestore, mengubah mode AUTO/MANUAL, menyalakan/mematikan relay, dan melihat riwayat perubahan status.
- **Firmware ESP32** (`firmware/leumpo_hybrid/`) yang membaca sensor, menjalankan logika FSM, lalu mengirim status ke Firestore dan menerima perintah lewat MQTT.

## Dashboard

| File | Isi |
|---|---|
| `index.html` | Dashboard live: jam, indikator koneksi Firebase, mode AUTO/MANUAL, status lampu (FSM), brightness (%), toggle relay, deskripsi status |
| `riwayat.html` | Riwayat status dari subkoleksi `status_history`, diurutkan dari yang terbaru |

Dashboard mendengarkan dokumen `devices/light_001` lewat `onSnapshot`, jadi perubahan langsung tampil tanpa refresh.

### Menjalankan

Tidak ada build step, cukup sajikan sebagai file statis:

```bash
python -m http.server 8000
```

Buka `http://localhost:8000`. Jangan buka lewat `file://` agar koneksi Firestore berjalan.

Isi konfigurasi Firebase di kedua file (bagian `firebaseConfig`) dengan nilai dari Firebase Console:

```js
apiKey: "ISI_FIREBASE_API_KEY",
authDomain: "ISI_FIREBASE_PROJECT_ID.firebaseapp.com",
projectId: "ISI_FIREBASE_PROJECT_ID",
storageBucket: "ISI_FIREBASE_PROJECT_ID.firebasestorage.app",
messagingSenderId: "ISI_MESSAGING_SENDER_ID",
appId: "ISI_FIREBASE_APP_ID",
```

Ganti `LIGHT_DEVICE_ID` (sekarang `light_001`) jika memakai perangkat lain.

## Firmware ESP32

Firmware final ada di `firmware/leumpo_hybrid/leumpo_hybrid.ino`.

Yang dikerjakan:

- Sinkronisasi waktu NTP (WIB) untuk menentukan siang/malam; relay menyala otomatis di malam hari.
- Pembacaan LDR untuk kecerahan, deteksi kedip (flicker), dan pengukuran tegangan AC lewat ZMPT101B.
- FSM status lampu: `S0_NORMAL`, `S1_REDUP`, `S2_BERKEDIP`, `S3_RUSAK`.
- Tombol fisik untuk override manual.
- Mengirim status ke Firebase Firestore (`devices/light_001` + `status_history`) dan topik MQTT (`esp32/light/relay`, `esp32/light/brightness`, `esp32/power/status`).
- Menerima perintah MQTT (`esp32/light/command`, `esp32/system/command`).

### Pin

| Komponen | GPIO |
|---|---|
| Relay | 26 |
| Tombol | 4 |
| LDR | 32 |
| ZMPT101B (sensor tegangan AC) | 36 |

### Library

- `PubSubClient` (MQTT)
- `ArduinoJson` (parsing JSON Firestore)

### Konfigurasi

Isi bagian berikut sebelum upload:

```cpp
const char* ssid = "ISI_SSID_WIFI";
const char* password = "ISI_PASSWORD_WIFI";

const char* firebase_project_id = "ISI_FIREBASE_PROJECT_ID";
const char* firebase_api_key = "ISI_FIREBASE_API_KEY";
```

MQTT memakai broker publik `broker.emqx.io` (port 1883). Untuk produksi, ganti dengan broker milik sendiri.

Nilai `OFFSET_VOLTAGE` dan `CALIBRATION_FACTOR` adalah hasil kalibrasi perangkat; sesuaikan lagi jika rangkaian berbeda.

## Model data Firestore

```
devices/light_001
  currentStatus : "normal" | "redup" | "berkedip" | "rusak"
  brightness    : number (%)
  relayState    : boolean
  systemMode    : "AUTO" | "MANUAL"
  description   : string
  status_history/{autoId}
    timestamp   : Timestamp
    ...status saat itu

commands/light_001_cmd        perintah kontrol dari dashboard ke perangkat
```

## Batasan

- Tanpa autentikasi pengguna. Siapa pun yang membuka halaman memakai kredensial Firebase yang sama; keamanan bergantung pada Security Rules Firestore.
- Dashboard hanya menampilkan status. Perhitungan FSM dan kontrol relay dilakukan di firmware.
- Kalibrasi sensor tegangan perlu dilakukan ulang di perangkat lain.
- Hanya firmware final yang disertakan; versi eksperimen (LDR saja, MQTT saja, FSM tanpa sensor tegangan) tidak dimasukkan.
- Belum ada test otomatis.

---

**Muhammad Ikhwan Maulana** — proyek IoT PJU, 2025.
