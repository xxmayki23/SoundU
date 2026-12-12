# SoundCloud Wii U — WUHB (на основе порта Spotify-WiiU)

Нативное приложение для Aroma/Wii U Homebrew Launcher, собранное из `spotify-wiiu-main.zip`
(Downloads/spotify-wiiu-main.zip): от Spotify-порта взяты жизненный цикл WUT-приложения
(`src/main.cpp`, сеть/curl/NSSL, лог на SD), SDL2-окно/рендер/TTF и система сборки WUHB.
Spotify Connect/SPIRC/Ogg-Vorbis заменены на SoundCloud API v2 + HLS/AAC-стриминг (fMP4-демукс + FAAD2 → SDL audio; MP3-потоки — как фолбэк через minimp3).

## Файлы

- `soundcloud-wiiu.wuhb` — готовый файл: копировать в `sd:/wiiu/apps/soundcloud-wiiu.wuhb`
  (или переименовать в `soundcloud-wiiu/soundcloud-wiiu.wuhb` по вкусу Homebrew Launcher)
- `src/soundcloud/client.cpp` — весь нативный клиент: чарты, поиск, очередь, лайки/история
- Плеер стриминговый: curl-поток → кольцевой буфер 4 МиБ → декодер; старт после ~64 КиБ, память ограничена и не растёт с длиной трека (весь файл в RAM не качается)
- HLS-only потоки (`.m3u8`) честно помечаются в статусе вместо молчания
- `content/web/` — перенесённый веб-клиент (index.html/css/js) внутри WUHB для браузера Wii U
- `web/` — та же веб-версия в корне репозитория (`python3 -m http.server` в папке web/)
- `proxy/worker.js` — исходник прокси из веб-версии: ключ только на сервере

## Настройка (на SD-карте)

Папка `sd:/wiiu/apps/soundcloud-wiiu/content/`:

- `client_id.txt` — Client ID из soundcloud.com → Your apps (если пусто — укажите proxy.txt)
- `proxy.txt` — URL Cloudflare Worker (см. web-вариант), тогда client_id не нужен на консоли
- `queries.txt` — пресеты поиска, по одному на строку; кнопка Y листает их
- `liked.txt`, `history.txt` — приложение ведёт само

## Поиск со своей клавиатурой

Вкладка Search → кнопка **Y** (или клик правого стика) открывает **системную** клавиатуру
Wii U (SWKBD через SDL): ввод с GamePad, подсказки слов, раскладка системы
(EN или RU — как выбран язык на консоли). Если системная клавиатура недоступна,
автоматически включается запасная собственная экранная клавиатура.
Запросы из `queries.txt` остаются пресетами по умолчанию.

## Управление

↑/↓ — выбор · A — играть/пауза · X — пауза (без трека: shuffle) · Y — жанр/запрос/лайк ·
L/R — вкладки Home/Search/Liked/History (Home и Search при переходе обновляются) · ←/→ — перемотка ±10 с · ZL/ZR — прош./след. трек ·
+/− — громкость · клик правого стика — repeat · клик левого стика (L3) — выход звука: TV → GamePad → TV+GamePad (сохраняется) · B — выход

## Сборка

```sh
export DEVKITPRO=/opt/devkitpro
make clean && make   # → soundcloud-wiiu.wuhb
```

Ограничения: поиск по статичным пресетам из queries.txt (системная экранная клавиатура
Wii U в homebrew не подключена), обложки не скачиваются, OAuth-лайки от имени аккаунта —
только локальные (liked.txt); для аккаунтных операций используйте веб-версию в content/web.

## Тихая загрузка (без системного звука загрузки)

> Важно: TGA-картинки в патченном wuhbtool должны байт-в-байт повторять формат
> FreeImage стокового wuhbtool (ориентация bottom-left, дескриптор 0x00/0x08,
> футер TRUEVISION-XFILE). Раньше там была ориентация top-left (0x20) — Wii U
> показывал приложение как «сломанные данные». Патченный бинарник лежит в
> `tools/wuhbtool-patched-macos`.


Как у обычного хоумбрю: на экране загрузки — сплеш-картинки SoundCloud (TV 1280×720, DRC 854×480),
а вместо стандартного звука системы играет встроенный **тихий** `bootSound.btsnd`
(1 секунда тишины, 48 кГц стерео, заголовок 8 байт).

Стоковый `wuhbtool` из devkitPro не умеет `--boot-sound`, поэтому финальная перепаковка
делается патченным wuhbtool (сборка в `/tmp/wuhbtool-bin/wuhbtool`, исходники — `/tmp/wut-tools`):

```
/tmp/wuhbtool-bin/wuhbtool soundcloud-wiiu.rpx soundcloud-wiiu.wuhb \
  --content=$PWD/content --name="SoundU" --short-name="SoundU" \
  --author="WiiU Homebrew" --icon=$PWD/meta/icon.png \
  --tv-image=$PWD/meta/tv-splash.png --drc-image=$PWD/meta/drc-splash.png \
  --boot-sound=$PWD/meta/bootSound.btsnd
```

Проверка: `strings soundcloud-wiiu.wuhb | grep -E "bootSound|bootTvTex|bootDrcTex"`
должна показать все три файла. Обычный `make` пересобирает .wuhb со сплешами,
но без boot-sound — после него нужно повторить перепаковку выше.

