# iPadLink — Çift Yönlü USB-C iPad Monitör & Apple Pencil Köprüsü

**iPadLink**, iPad Air M3'ü yalnızca **standart bir USB-C kablosuyla** Windows 11 bilgisayarına bağlayıp sıfır takılmayla çift yönlü çalıştırmak için geliştirilmiş tek amaçlı, hafif ve donanım hızlandırmalı bir uygulamadır.

- **Mod 1 (`Win → iPad`)**: Gerçek ikinci monitör (Parsec VDD) + sıfır kopya AMD AMF (RX 9060 XT VCN 5 HEVC/H.264 Ultra-Low-Latency) + iPad M3 VideoToolbox/Metal render + **Apple Pencil öncelikli Windows Ink (`PT_PEN`)** (basınç, eğim, hover, barrel roll, çift dokunma silgi, Apple Pencil Pro sıkma, akıllı palm rejection).
- **Mod 2 (`iPad → Win`)**: ReplayKit Broadcast Upload Extension (`iPadLinkBroadcast`) üzerinden tam ekran M3 HEVC 60fps ters aktarım + **48 kHz stereo PCM ses** (WASAPI) + **Windows 11 yerel Bluetooth HID (`0x1812`)** fare/klavye ile iPad kontrolü (ek dongle gerekmez, AssistiveTouch gerekmez).
- **Tek tıkla mod geçişi**: Aynı anda tek mod aktiftir; Mod 2'ye geçince Parsec VDD temizce kapanır, Mod 1'e dönünce tekrar açılır (kablo tak-çıkar gerekmez).

---

## Proje Yapısı

```text
iPadLink/
├── shared/                    # Ortak C++20 ikili protokol, Annex-B, usbmuxd plist & birim testleri
├── windows/                   # C++20 Windows uygulaması (DXGI, AMD AMF, MF, Parsec VDD, Ink, WASAPI, BLE HID)
├── ipad/                      # Swift / Metal / VideoToolbox iPad uygulaması + ReplayKit uzantısı (XcodeGen)
├── scripts/
│   ├── setup-windows.ps1      # Tek seferlik Windows sürücü, çözünürlük ve BLE doğrulama betiği
│   └── verify_protocol_sync.py# C++ <-> Swift protokol eşitlik ve YAML doğrulayıcı
└── .github/workflows/build.yml# Mac'siz otomatik .exe ve imzasız .ipa derleme hattı
```

---

## 1. Mac Olmadan `.exe` ve `.ipa` Üretme (GitHub Actions)

Bu klasörü kendi GitHub deponuza gönderin (push):

```bash
git remote add origin https://github.com/<KULLANICI>/<REPO>.git
git push -u origin main
```

Push sonrası GitHub **Actions** sekmesinde üç iş otomatik çalışır:
1. **Protocol Unit Tests & Sync Check (Linux)** — `shared/` testlerini GCC + Clang (`-Werror`) ile çalıştırır ve C++↔Swift protokol uyumunu doğrular.
2. **Build Windows Host (`iPadLink.exe`)** — `iPadLink-Windows-x64` artifact'ını üretir (`iPadLink.exe` + `setup-windows.ps1` + `README.md`).
3. **Build Unsigned iPadOS IPA** — XcodeGen ile `iPadLink.ipa` (içinde gömülü `iPadLinkBroadcast.appex` ile) üretir ve `iPadLink-iPadOS-unsigned-ipa` artifact'ı olarak sunar.

---

## 2. iPad'e Kurulum (Sideloadly / AltStore / SideStore)

- İndirdiğiniz `iPadLink.ipa` dosyasını Windows'ta **Sideloadly** (veya AltStore / SideStore) ile ücretsiz Apple ID'niz kullanarak iPad'e yükleyin.
- Ücretsiz Apple ID kullanıldığında:
  - `iPadLink` + `iPadLinkBroadcast` toplam **2/3 App ID** kullanır (App Group entitlement gerektirmez).
  - 7 günde bir yenileme gerekir.
- İlk kurulum sonrası iPad'de: **Ayarlar → Genel → VPN ve Aygıt Yönetimi** → geliştirici sertifikasına güvenin.

---

## 3. Windows Tek Seferlik Kurulum

1. **Apple Devices** (Microsoft Store'dan *Apple Aygıtları*) veya *iTunes* kurun. iPad'i USB-C ile bağlayıp **Bu Bilgisayara Güven** onayını verin.
2. **Parsec Virtual Display Driver (WHQL)** sürücüsünü kurun: [github.com/nomi-san/parsec-vdd/releases](https://github.com/nomi-san/parsec-vdd/releases).
   *(Windows Test Modu açılmaz, Vanguard/FACEIT gibi anti-cheat'ler etkilenmez.)*
3. PowerShell'i **Yönetici olarak** açıp kurulum betiğini çalıştırın:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\setup-windows.ps1
   ```
   Bu betik `usbmuxd` (`127.0.0.1:27015`), Parsec VDD durumu ve Bluetooth BLE Peripheral Role desteğini kontrol eder, ayrıca `HKLM\SOFTWARE\Parsec\vdd` altına 5 özel iPad Air M3 çözünürlüğünü (`2360x1640@60`, `2732x2048@60`, `1920x1334@60`, `2048x1536@60`, `1480x1028@60`) ekler.
   *(Windows açılışında otomatik başlamaz; istediğinizde `iPadLink.exe` çalıştırın.)*
4. Özel çözünürlüklerin görünmesi için **Aygıt Yöneticisi → Görüntü Bağdaştırıcıları → Parsec Virtual Display Adapter** cihazını devre dışı bırakıp tekrar etkinleştirin (veya PC'yi yeniden başlatın).

---

## 4. Kullanım

### Mod 1: Windows → iPad (İkinci Monitör + Apple Pencil)
1. iPad'i USB-C kablosuyla bağlayın ve `iPadLink` uygulamasını açın.
2. Windows'ta `iPadLink.exe` çalıştırın. Otomatik bağlanır, Parsec VDD sanal ekranı açılır.
3. Sistem tepsisindeki ikona tıklayarak mini kontrol panelinden kalite (**Retina / Dengeli / Hızlı**), codec (**HEVC / H.264**), kalem modu (**Windows Ink / Fare**), **Pencil Pro Sıkma** aksiyonu ve **Yön Kilidi** ayarlarını değiştirebilirsiniz.
4. iPad'de **3 parmak dokunuş** veya sağ üstteki **`•••`** düğmesiyle hızlı menü açılır (*Sadece Kalem Kilidi*, *Windows Ink / Fare*, *Yön Kilidi*, *HUD*).
5. **Apple Pencil**:
   - Kalem yaklaştığında (hover) veya temas halindeyken (ve kalktıktan 350 ms sonrasına kadar) avuç içi/parmak otomatik yoksayılır.
   - **Çift dokunma (Double-Tap)**: Silgi / Kalem geçişi.
   - **Sıkma (Pencil Pro Squeeze)**: Varsayılan Sağ Tık (ayardan `Ctrl+Z` veya Silgi yapılabilir).

### Mod 2: iPad → Windows (Tam Ekran Ters Aktarım + Ses + PC Fare/Klavye)
1. Windows kontrol panelinde **`Mod 2: iPad → Win`** düğmesine tıklayın (Parsec VDD kapanır, D3D11 izleyici penceresi açılır).
2. iPad'de **Ekranı Windows'a Aktar** düğmesine basıp **`iPadLink Ekran Yayını`** → **Yayını Başlat** seçin.
3. iPad'in sesi otomatik olarak Windows hoparlör/kulaklığına gelir (uygulama sesi; mikrofon hariç).
4. **PC Fare/Klavye Kontrolü (BLE HID)**: İlk kullanımda iPad **Ayarlar → Bluetooth** bölümünden bilgisayarınızı bir kez eşleştirin. Ardından Windows izleme penceresine sol tıkladığınızda fare/klavye iPad'e kilitlenir (`Ctrl` → `Cmd`, `Ctrl+H` → Ana Ekran). Çıkmak için **`Ctrl+Alt`** (veya `Alt+Tab`).
5. **İzleyici Kısayolları**:
   - `F11` veya çift tık: Tam Ekran
   - `Ctrl+T`: Her Zaman Üstte (Always on Top)
   - `Ctrl+S`: PNG Ekran Görüntüsü (`Resimler\iPadLink\`)
   - `Ctrl+M`: Sesi Sustur
   - `Ctrl+H`: İstatistik Başlığını Gizle/Göster (fare kilitli değilken)
   - `Ctrl+Shift+M`: Mod 1'e (`Win → iPad`) geri dön

---

## Bilinen Sistem Kısıtları
- **Windows UIPI**: Normal yetkiyle çalışan `iPadLink.exe`, "Yönetici olarak çalıştırılmış" pencerelere Mod 1'de kalem/fare girdisi gönderemez.
- **DRM İçerik**: Netflix/Disney+ gibi korumalı uygulamalar Apple ReplayKit kısıtı nedeniyle Mod 2'de siyah görünür.
- **Parsec VDD**: Kayıt defterinde en fazla 5 özel çözünürlük yuvası (`0..4`) destekler.
