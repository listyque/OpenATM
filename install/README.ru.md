[English](README.md) · **Русский**

# OpenATM · установка и восстановление

| ![Главное меню](../showcase/media/glacier-dark.png) | ![Платформы](../showcase/media/00-orchid.png) |
| --- | --- |
| Multiboot выбирает систему | Retro Launcher запускает игры |

Оба снимка с Project X. На XGB35 расположение элементов отличается.

| Что у вас сейчас | Куда перейти |
| --- | --- |
| Заводская приставка или пустая карта | [XGB35](#xgb35) · [Project X](#project-x) |
| Уже работает OpenATM | [Языки и палитры](#microsd) · [Ядра NES, N64, PSX](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/INSTALL.ru.md) |
| SuperX или Onion с RetroArch | [Вариант FCEUmm для glibc](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/INSTALL.ru.md) |
| Собираете собственную прошивку | [Multiboot для интеграции](#multiboot) |

<a id="sd-preview"></a>

## OpenATM SD · Preview 1

После прошивки · **[35 ядер · 52 системы](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/INSTALL.ru.md)　·　[6 игровых портов](https://github.com/listyque/OpenATM-Game-Ports/blob/main/README.ru.md)**

> [!WARNING]
> **Тестовая версия для 256 МиБ.** Установка и откат проверены в ARM QEMU. Холодный старт на приставках ещё не проверен. Штатный обновлятор записывает начало UPGRADE до проверки модели. Даже при совпадении версии нужен независимый способ восстановления.

| Приставка | Заводская версия | Файл |
| --- | --- | --- |
| [Project X](https://github.com/listyque/OpenATM-ProjectX/releases/tag/openatm-sd-preview-1) | 2.0.00.250902.1444 | [update.zip · 473 МБ](https://github.com/listyque/OpenATM-ProjectX/releases/download/openatm-sd-preview-1/update.zip) |
| [XGB35](https://github.com/listyque/xgb35-firmware/releases/tag/openatm-sd-preview-1) | 2.0.00.240519.1725 | [update.zip · 468 МБ](https://github.com/listyque/xgb35-firmware/releases/download/openatm-sd-preview-1/update.zip) |

1. Скопируйте **один** файл для своей приставки в корень пустой microSD от 16 ГБ с первым разделом FAT32 (MBR). Сохраните имя `update.zip`. Не распаковывайте.
2. Вставьте карту в выключенную приставку, подключите питание и включите. Подтвердите обновление, если появится запрос.
3. Оставьте питание и карту подключёнными до завершения перезапуска. Установщик сохраняет семь разделов в `atm-setup/backup`. Не публикуйте эту папку.

**Возврат на сток.** Выключите приставку и извлеките карту. Для удаления переключателя после установки скопируйте `restore/update.zip` с карты этой же приставки в корень пустой FAT32-карты и запустите обновление. Восстанавливаются MISC вашей консоли и заводской шаблон UPGRADE. Предыдущие изменения UPGRADE теряются.

На XGB35 доступно меню в RAM без сервисов UBI. Project X включает драйверы PowerVR. Отладочный сервер ADB и образ Wi-Fi исключены. Ниже описаны отдельные способы установки и восстановления. Для Preview 1 выполнять их не нужно.

## XGB35

1. Сверьте [плату, экран и NAND](https://github.com/listyque/xgb35-firmware/blob/main/docs/hardware.ru.md). В документации разобрана LLW7051-057-MAIN-BOARD V2.0 от 19.07.2022 с панелью XXL03518B. При отличиях остановитесь.
2. Сохраните исходную карту целиком. До изменений внутренней памяти сделайте и проверьте резервную копию именно своего устройства по [руководству ADFU](https://github.com/listyque/xgb35-firmware/blob/main/recovery/adfu/README.ru.md). Комплект восстановления предназначен для диагностики и возврата к рабочему состоянию.
3. Для [установщика мультизагрузки на отдельную карту](https://github.com/listyque/xgb35-firmware/blob/main/multiboot/README.ru.md) нужны загрузка из RAM, ADB, локальный образ загрузки, Alpine и совместимые SYSTEM и RES для 480 × 320. В ZIP меню этих файлов нет. При отсутствии любого компонента дальше не идите.
4. В папке установщика можно проверить файлы без записи командой `python install_sd.py --inputs "D:\build-artifacts"`. При ошибке сверки остановитесь. Этап установки в руководстве **стирает карту**. Используйте запасную. Не подставляйте разделы из пакета восстановления с профилем 1024 × 600.
5. После выключения проверьте холодный старт с подготовленной картой, изображение, **A** и **B**. При сбое выключите приставку и верните исходную карту. Это отменяет только изменения на microSD.

## Project X

Проверенная схема загрузки использует штатный U-Boot, настройки MISC и набор связанных файлов `openatm/boot/uImage`, `ramdisk.img` и `kernel.dtb`. Установщик для тестовой консоли зависел от её заводских разделов. Версия 2.0.00.250902.1444 сама по себе не подтверждает совместимость. В прежнем тестовом образе были закрытые компоненты PowerVR и Wi-Fi.

* **Первая установка.** Оставьте заводскую систему до появления комплекта под вашу ревизию. [Профиль платы](https://github.com/listyque/OpenATM-ProjectX/blob/main/README.ru.md) нужен для сборки. Пакеты XGB35 несовместимы.
* **Если уже установлен загрузчик OpenATM с возвратом в сток.** Для обычного обновления данных ниже оставьте `openatm/boot` и MISC без изменений. Для проверки штатной загрузки выключите приставку и извлеките карту. Это не восстанавливает MISC. При сбое загрузки с картой верните её проверенную копию.
* **Откат прошивки.** Потребуется собственная проверенная копия затронутых разделов и инструкция именно от установленной сборки. Чужой OTA может записать несовместимый MISC. Если не уверены в происхождении файла в корне карты, не запускайте обновление.

## microSD

[Скачать языки и 12 палитр](downloads/OpenATM-Languages-Palettes.zip) · [SHA-256](downloads/SHA256SUMS)

1. Для установленного OpenATM с папкой `openatm` скачайте архив и сравните результат `Get-FileHash .\OpenATM-Languages-Palettes.zip -Algorithm SHA256` с таблицей SHA-256.
2. Выключите приставку. Скопируйте на ПК `openatm/config/palettes.tsv` и оба файла `openatm/languages/ru/multiboot.tsv`, `openatm/languages/en/multiboot.tsv`. Отметьте отсутствующие файлы.
3. Распакуйте на ПК. Перенесите папку `openatm` в корень карты с объединением каталогов. Проверьте, что нет двойной папки `openatm/openatm`. Пакет сохраняет выбор языка и настройки автозапуска.
4. Безопасно извлеките карту и запустите Multiboot. Проверьте русский и английский в настройках, светлый и тёмный варианты оформления. Для отката верните свои три файла, удалив только новые файлы, которых раньше не было.

## Multiboot

[Project X](downloads/Multiboot-project-x.zip) · [XGB35](downloads/Multiboot-xgb35.zip) · [Сборка в один клик](multiboot/README.md) · [Контрольные суммы](downloads/SHA256SUMS)

Каждый ZIP содержит ARMv7-меню `openatmshell` и его исходники. Проверен запуск встроенного теста CPU в ARM QEMU на обоих профилях. Загрузка этих сборок на реальных устройствах пока не проверена. Для интеграции нужен совместимый init. [Linux 3.x](https://github.com/listyque/OpenATM/tree/linux-3.x) и [Linux 7.x с Mesa](https://github.com/listyque/OpenATM/tree/linux-7.x-mesa) содержат исходники портов.
