# Bot — внутренний мод для Standoff 2 (arm64)

Игровой бот для Standoff 2: скан карты рейкастами, A* навигация, аим, ESP, автозакупка, меню на ImGui и отчёты
о матче в Telegram. Всё в одном native-модуле, который грузится через подменённый `libmain.so` (рут на телефоне).

**Готовые файлы:** https://github.com/KOFA14888/Bot/releases/latest
(`libstandoff.so`, `libmain.so`, `loader.apk` + `.sha256`).

Состояние честно: код собран настоящим NDK в CI, APK собран и подписан; **на телефоне ничего из этого ещё не
запускалось** — первый запуск и калибровка описаны в `HANDOFF.md`, раздел 8.

## Быстрый старт

С ПК (нужен root, adb и собранный `dist/libstandoff.so`):

```bash
python native/build.py                       # или взять .so из релиза
python injector/deploy_adb.py probe
python injector/deploy_adb.py deploy --temp-root --cleanup-after 20
```

Без ПК: `adb install -r loader.apk` → открыть «Loader» → «Проверить устройство» → «Установить мод».

## Сборка

```bash
python native/build.py --silent       # без logcat; --tag NAME / --random-tag / --ndk PATH
bash apk-injector/build_apk.sh        # нужен JDK 11+ и Android SDK (aapt2, d8, apksigner), Gradle не нужен
```

Обе команды так же выполняются в CI (`.github/workflows/build.yml`); релиз создаётся на теге `v*`:

```bash
git tag -a v1.0.3 -m "v1.0.3" && git push origin v1.0.3
```

## Что внутри

| Каталог | Что это |
|---|---|
| `native/` | C++ мод: хуки IL2CPP (`shadowhook`), ESP, аим, бот, навигация, меню, Telegram, скрытность |
| `injector/` | `patch_main.py` (стаб-загрузчик в `libmain.so`), `verify_stub.py` (проверка патча), `deploy_adb.py` (деплой по adb) |
| `apk-injector/` | APK, который делает то же самое с телефона: патчер и деплой на Java |
| `native/src/offsets.h` | Все смещения сборки + блок «NOT CONFIRMED»: чего нет и чем заменено |
| `HANDOFF.md` | Подробно: как работает, что проверено, что неизвестно, калибровка, скрытность |

## Ограничения, о которых сказано прямо

* Смещения — под конкретную сборку (`com.axlebolt.standoff2.huawei`, `libunity.so` extent `0xD6465B8`). На другой
  сборке мод откажется работать, а не «тихо поедет».
* Серебро и фраги точны только при настроенной цепочке/подтверждённом киллфиде (см. `HANDOFF.md` 5.1–5.2).
* «Незаметности» в памяти не существует: хуки видны проверкой целостности кода, инжектированная библиотека —
  сравнением списка отображённых модулей с `base.apk`. Мод уменьшает файловые и логовые следы, но не обещает
  отсутствие бана (`HANDOFF.md`, раздел 4).
