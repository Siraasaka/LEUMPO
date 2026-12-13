# LEUMPO

Dashboard web **Sistem Pemantauan dan Kontrol Lampu Penerangan Jalan Umum (PJU)** berbasis IoT. Menampilkan status lampu secara realtime dari Firebase Firestore, mengubah mode AUTO/MANUAL, menyalakan/mematikan lampu, dan menampilkan riwayat perubahan status.

Repo ini berisi **dashboard saja** — firmware ESP32 yang mengirim data tidak disertakan.

## Halaman

| File | Isi |
|---|---|
| `index.html` | Dashboard live: jam, indikator koneksi, mode AUTO/MANUAL, status lampu (FSM), brightness (%), toggle relay, deskripsi status |
| `riwayat.html` | Riwayat status lampu dari subkoleksi `status_history`, diurutkan dari yang terbaru |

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

Dashboard mendengarkan `devices/light_001` lewat `onSnapshot`, jadi perubahan langsung tampil tanpa refresh.

## Menjalankan

Tidak ada build step — dua file HTML statis:

```bash
python3 -m http.server 8000
```

Buka `http://localhost:8000`. Jangan buka lewat `file://` agar koneksi Firestore berjalan normal.

Konfigurasi Firebase (`apiKey`, `projectId`, `authDomain`, `storageBucket`) ditulis langsung di kedua file. Itu memang nilai publik untuk aplikasi web Firebase; **keamanan sebenarnya bergantung pada Security Rules Firestore**, bukan pada penyembunyian API key.

Ganti `LIGHT_DEVICE_ID` (sekarang `light_001`) jika memakai device lain.

## Batasan

* Hanya dashboard. Firmware pembaca sensor/pengendali relay tidak ada di repo ini, sehingga repo tidak bisa dipakai end-to-end tanpa perangkat.
* Data contoh bisa dibuat lewat `addTestData()` di `riwayat.html` untuk uji tampilan.
* Tanpa autentikasi pengguna — siapa pun yang membuka halaman memakai kredensial Firebase yang sama.
* Belum ada test otomatis.
* Status FSM (`normal`, `redup`, `berkedip`, `rusak`) dihitung di sisi perangkat/cloud; dashboard hanya menampilkan.

---

**Muhammad Ikhwan Maulana** — proyek IoT PJU, 2025.
