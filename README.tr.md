# Linux için TFTP sunucusu

[English](README.md)

C ile yazılmış, [RFC 1350](https://www.rfc-editor.org/rfc/rfc1350) tabanlı küçük bir TFTP sunucusu. C kütüphanesi dışında bağımlılığı yoktur.

- İstemciler `octet` ve `netascii` modlarında dosya indirip yükleyebilir.
- Her aktarım ayrı bir süreçte çalışır; aynı anda en fazla 64 aktarım yapılır.
- Kaybolan paketler 1 saniye sonra yeniden gönderilir, bekleme süresi her denemede ikiye katlanır. 5 deneme yanıtsız kalırsa aktarım sonlandırılır.
- Yüklenen dosya, ancak aktarım tamamlanınca eskisinin yerine geçer. Bunun için dosyanın yanı sıra dizinde de yazma izni gerekir.

## Derleme

GCC veya Clang ile CMake 3.22 veya üstü gerekir. Sunucu Linux 5.6 ve üstünde çalışır.

```sh
cmake -B build
cmake --build build
sudo cmake --install build   # isteğe bağlı, /usr/local/bin altına kurar
```

## Kullanım

```sh
build/tftp-server [seçenekler] <dizin> [port]
```

`--max-upload BOYUT` daha büyük yüklemeleri reddeder. `BOYUT` bayt cinsindendir veya `K`, `M`, `G` ile biter (1024'ün katları). İstemcinin gönderdiği baytlar, `netascii` dönüşümünden önceki halleriyle sayılır. Verilmezse sınır yoktur ve bir istemci diski doldurabilir.

Örneğin `/srv/tftp` dizinini 6969 portundan, en fazla 10 MB'lık yüklemelerle paylaşmak için:

![Sunucu terminali: bir indirme, bir yükleme, bulunamayan bir dosya ve paylaşılan dizinin dışında kaldığı için reddedilen bir yol](docs/images/server.png)

curl ile indirme ve yükleme:

```sh
curl -o firmware.bin tftp://192.168.1.20:6969/firmware.bin
curl -T switch.cfg tftp://192.168.1.20:6969/switch.cfg
```

Aynı oturumun istemci tarafı:

![İstemci terminali: curl komutları ve sonuçları](docs/images/client.png)

Varsayılan port 69'dur. 1024'ün altındaki portlar normalde ek yetki ister. Programı root olarak çalıştırmamak için yalnızca bu yetkiyi verebilirsiniz:

```sh
sudo setcap cap_net_bind_service=+ep /usr/local/bin/tftp-server
```

## Güvenlik

TFTP'de parola ve şifreleme yoktur. Porta erişebilen herkes paylaşılan dosyaları okuyabilir; sunucuyu çalıştıran kullanıcının yazma izni olan yerlerde dosya oluşturabilir ve var olanların üzerine yazabilir. Sunucuyu yalnızca güvendiğiniz ağlarda kullanın ve bu iş için ayrı bir dizin paylaşın.

Paylaşılan dizinin dışındaki yollar reddedilir; çekirdek bunu sembolik bağlantılar için de uygular. Dizin içindeki bir dosyaya verilen göreli bağlantı indirmede çalışır. Dışarı çıkan bağlantılar, mutlak bağlantılar ve bağlantı üzerine yapılan yüklemeler reddedilir. Başka bir yerdeki dosyaları paylaşmak için bind mount kullanın.

## Sınırlamalar

- Yalnızca IPv4 desteklenir.
- `blksize` ve `tsize` gibi seçeneklerin pazarlığı (RFC 2347) desteklenmez. Bunları isteyen istemcilere standart 512 baytlık bloklar gönderilir.

## Geliştirme

```sh
ctest --test-dir build --output-on-failure   # Python 3.8 veya üstü gerekir
```

Testleri AddressSanitizer ve UndefinedBehaviorSanitizer ile çalıştırmak için:

```sh
cmake -B build-asan -DSANITIZE=ON
cmake --build build-asan
ctest --test-dir build-asan --output-on-failure
```

Programın iç yapısı [tasarım dokümanında](docs/design.md) (İngilizce) diyagramlarla anlatılır. Kaynak dosyaların listesi [İngilizce README](README.md#development) içindedir.

## Lisans

[MIT](LICENSE)
