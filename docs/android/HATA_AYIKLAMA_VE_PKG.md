# Hata ayıklama ve PKG kurulumu

## Hata ayıklama seviyeleri

Uygulamada: Ayarlar → Genel → **DEBUG**. Seviye bir sonraki oyun açılışında geçerli olur.

| Seviye | adb adı | Ne kaydeder |
|---|---|---|
| Kapalı | `off` | Hiçbir ek kayıt yok. Oynarken ve FPS ölçerken bunu kullanın. |
| Temel | `basic` | Emülatör günlüğü, bellek raporu, GPU çökme işaretleri. |
| Performans | `perf` | Temel + CPU/GPU süreleri, gönderim ve yükleme istatistikleri. |
| Sistem çağrıları | `calls` | Temel + her sistem fonksiyonunun ilk çağrıları. Açılmayan oyunlar için. |
| Her şey | `full` | Performans + sistem çağrıları. En yavaşı. |

Çıktı klasörü `/sdcard/YasminS5/debug` (dosya erişim izni yoksa `Android/data/com.yasmins5.app/files/debug`):

- `live.log`: çalışan oyunun canlı günlüğü; `previous-live.log`: bir önceki.
- `session.txt`: seviye, değişkenler ve emülatörün gerçek argümanları.
- `YasminS5-diagnostics-*.zip`: tam rapor. Debug açık bir oyundan sonra uygulamaya dönünce kendiliğinden
  oluşur; son 5 tanesi saklanır.
- `shaders/`: yalnızca "shader kaydet" açıksa.

Vulkan doğrulama katmanı bu APK'da yoktur (`-PkytyValidationLayer` ile ayrı derlenir).

## adb ile

```bash
tools/yasmin-adb.sh help
```

Tipik bir tur:

```bash
tools/yasmin-adb.sh level perf
```

```bash
tools/yasmin-adb.sh run PPSA21567
```

```bash
tools/yasmin-adb.sh report .
```

`live "anahtar=değer"` çalışan oyunun ayarını yeniden başlatmadan değiştirir (debug seviyesi açıkken).
Komutlar `android.permission.DUMP` ister: adb kabuğunda vardır, telefondaki başka uygulamalar alamaz.

lldb gibi araçlar için debuggable APK gerekir: Actions → Android APK → Run workflow → `debuggable`.

## PKG

- Yalnızca PS5 debug/fake paketleri (`\x7FFIH`) kurulur. Şifresi çözülmemiş mağaza paketleri ve PS4 paketleri (`\x7FCNT`)
  kurulmaz; uygulama nedenini söyler.
- Paket kurulurken klasöre çıkarılır: `<oyun klasörü>/<TITLE_ID>`. Hedef olarak dahili bellek, SD kart veya USB seçilebilir;
  diğer birimlerde `YasminS5/games` kullanılır ve kütüphane burayı da tarar. Eski addan kalan
  `KytyPS5Plus/games` klasörleri de taranır.
- Kurulum bildirimde sürer, iptal edilebilir. Yarım kalan kurulum silinir.
- SD kart exFAT olmalıdır; FAT32 4 GB üzeri dosya kabul etmez.
- Neden doğrudan bağlama değil: paketi okuyan kod GPL-3.0-or-later, emülatör çekirdeği GPL-2.0-only. İkisi aynı ikilide
  birleştirilemez; ayrı kitaplık olarak kalır. `.exfat` ve `.zar` imajları çıkarılmadan çalışır.
