# SoundU

![SoundU](meta/icon.png) ![Interface](meta/tv-splash.png)

Нативный клиент **SoundCloud для Nintendo Wii U** (Aroma / Wii U Homebrew Launcher).
Стриминг аудио, поиск, чарты, лайки и история — всё на консоли, без компьютера.

> Английская версия описания — ниже (*English summary*).  
> Не аффилировано с SoundCloud. Основано на оболочке [Spotify-WiiU](https://github.com/NicoChristmann/spotify-wiiu) (MIT).

## Возможности

- **Home (чарты)** — тренды SoundCloud по жанрам (All / Electronic / Hip-Hop / Rock / Ambient, кнопка Y).
- **Search** — поиск по SoundCloud через **системную клавиатуру Wii U** (SWKBD) + пресеты из `queries.txt`.
- **Liked** и **History** — отдельные вкладки; лайки и история сохраняются на SD и подхватываются при следующем запуске.
- **Load more** — строка «+ Load more» в конце Home/Search догружает следующие страницы списка.
- **Стриминговый плеер**: HLS/fMP4 (AAC) → демультиплексор → FAAD2 → SDL audio. Память ограничена кольцевым буфером 4 МиБ — трек целиком в RAM не качается. Низкая задержка вывода (очередь ~64 КиБ) и быстрая перемотка: вперёд — со сбросом очереди, назад — загрузка сразу с нужного сегмента плейлиста.
- **Обложки треков** скачиваются фоном и кэшируются на SD (`content/covers/`).
- **Вывод звука** переключается стиком L3: TV / GamePad / оба (настройка запоминается).
- Очередь воспроизведения, shuffle, repeat, перемотка ±10 с, громкость.
- Полная поддержка символов в интерфейсе (▶ ❚❚ ♥ ♪ стрелки, вьетнамская/кириллическая типографика — шрифт Arial Unicode, обрезанный под нужные диапазоны).
- Тихий boot-sound и сплеши TV/GamePad с интерфейсом приложения; выход по B — в меню Wii U.

## Управление

| Кнопка | Действие |
|---|---|
| ↑ / ↓ | выбор трека (вниз — до строки «Load more») |
| A | играть / пауза; на строке «Load more» — загрузить ещё |
| B | выход в меню Wii U |
| X | пауза, если что-то играет, иначе shuffle |
| Y | Home: следующий жанр · Search: клавиатура · Liked/History: лайк/анлайк |
| L / R | вкладки Home → Search → Liked → History |
| ← / → | перемотка ±10 с |
| ZL / ZR | предыдущий / следующий трек |
| + / − | громкость |
| Правый стик | Search: клавиатура · иначе repeat |
| Левый стик (L3) | выход звука TV / GamePad / оба |

## Установка

1. Скачай `soundcloud-wiiu.wuhb` из [Releases](../../releases) (или собери сам, см. ниже).
2. Скопируй в `sd:/wiiu/apps/soundcloud-wiiu.wuhb` на SD-карту.
3. Запусти из Homebrew Launcher (Aroma) или с иконки в меню Wii U (плагин homebrew_on_menu).

Данные приложения лежат в `sd:/wiiu/apps/soundcloud-wiiu/content/` (`liked.txt`, `history.txt`, `audio_mode.txt`, `covers/`). Папки создаются автоматически при первом запуске.

### Настройка API

SoundCloud API v2 требует `client_id`. Положи файл **`client_id.txt`** в `sd:/wiiu/apps/soundcloud-wiiu/content/` (ID можно взять на soundcloud.com → Your apps), либо укажите прокси в `proxy.txt` — тогда client_id на консоли не нужен (см. [`proxy/worker.js`](proxy/worker.js), Cloudflare Worker).

Пресеты поиска — `queries.txt` в той же папке, по одному запросу на строку.

## Сборка из исходников

Нужен [devkitPro](https://devkitpro.org/) с WUT (devkitPPC) и портлибами (SDL2, SDL2_ttf, curl).

```bash
export DEVKITPRO=/opt/devkitpro
make -j4
# → soundcloud-wiiu.wuhb (иконка, сплеши TV/DRC из meta/)
```

Перед сборкой положи свой `client_id.txt` в `content/` (в репозитории его нет — см. `.gitignore`).

> Обычная сборка `make` использует стоковый `wuhbtool` — с системным звуком загрузки.
> Для финальной сборки с **тихим boot-sound** используется патченный wuhbtool
> (`tools/wuhbtool-patched-macos`, опция `--boot-sound=meta/bootSound.btsnd`); подробности и предупреждение
> про формат TGA — в [README_WUHB_RU.md](README_WUHB_RU.md).

Иконка и сплеши генерируются скриптом [`tools/make_branding.py`](tools/make_branding.py)
(исходник иконки — `meta/sc-source.jpg`).

## Как это устроено

- `src/main.cpp` — жизненный цикл WUT-приложения: сеть (NSSL/curl), лог на SD (`SD:/soundcloud_log.txt`, пишется построчно — полезен при диагностике), выход в HOME Menu.
- `src/soundcloud/client.cpp` — весь клиент: API v2 (чарты = `/search/tracks` с жанром, т.к. `/charts/top` отдаёт 404), HLS-продюсер (плейлист → init.mp4 → сегменты fMP4), разбор `moof/traf/trun` и `esds`, декодер FAAD2, кольцевой буфер, системная SWKBD, кэш текстур и обложек, маршрутизация звука AX (TV/DRC).
- `vendor/` — cJSON, minimp3 (фолбэк для MP3-потоков), FAAD2, stb_image (декодирование обложек).
- `web/` — бонус: веб-версия клиента для браузера Wii U (`python3 -m http.server` в папке `web/`); `proxy/worker.js` — прокси для неё.

## Troubleshooting

- **Зависает на сплеше, лог пустой** — почти всегда виноват кэш плагина меню, а не приложение: удали `sd:/wiiu/homebrew_on_menu_plugin/` и содержимое папки приложения (сохрани `liked.txt`/`history.txt`, если нужны), оставь одну копию `.wuhb`.
- **Квадраты вместо символов** в названиях — экзотическая письменность вне шрифта; если в `content/` на SD лежит старый `font.ttf`, удали его (подхватится встроенный).
- Подробности — в `SD:/soundcloud_log.txt` (строки `cover …`, `HLS …`, `SWKBD …`).

## English summary

**SoundU** is a native SoundCloud client for the Nintendo Wii U (Aroma/homebrew).
It streams HLS/AAC audio (fMP4 demux + FAAD2), offers charts, search via the system
keyboard, liked/history tabs persisted on SD, background cover-art downloads,
load-more pagination, and switchable TV/GamePad audio output. Build with devkitPro/WUT
(`make`), requires a SoundCloud `client_id.txt` in `content/` (not committed).
Not affiliated with SoundCloud. Based on the Spotify-WiiU shell (MIT, see `LICENSE`).

## Лицензия

MIT (см. `LICENSE`). Автор базовой оболочки — Nico Christmann (Spotify-WiiU).
