![OpenATM](cover.png)

[English](README.md) · **RU**

[OpenATM](https://github.com/listyque/OpenATM/blob/main/README.ru.md)　 · 　[Project X](https://github.com/listyque/OpenATM-ProjectX/blob/main/README.ru.md)　 · 　[XGB35](https://github.com/listyque/xgb35-firmware)　 · 　[Эмуляторы](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/README.ru.md)　 · 　[Порты игр](https://github.com/listyque/OpenATM-Game-Ports/blob/main/README.ru.md)

---

# OpenATM

**[35 ядер · 52 системы](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/INSTALL.ru.md)　·　[6 игровых портов](https://github.com/listyque/OpenATM-Game-Ports/blob/main/README.ru.md)**

**[OpenATM SD · Preview 1 — установка и возврат на сток](https://github.com/listyque/OpenATM/blob/main/install/README.ru.md#sd-preview)** · Только QEMU, 256 МиБ

**[Установка, обновления и восстановление](install/README.ru.md)**

Linux для портативных консолей на базе Actions ATM7051H. Если настраиваете приставку впервые, начните со страницы устройства. Если OpenATM уже установлен, переходите к каталогам.

## Интерфейс в движении

| [Retro Launcher](showcase/README.ru.md#launcher) | [Multiboot](showcase/README.ru.md#multiboot) |
| --- | --- |
| [![Выбор платформы](showcase/media/00-orchid.png)](showcase/media/00-orchid.mp4) | [![Выбор системы](showcase/media/glacier-light.png)](showcase/media/glacier-light.mp4) |

[Восемь видео по 16 секунд и двенадцать палитр](showcase/README.ru.md) · Кадры сняты с LCD Project X.

## Выберите приставку

| Характеристика | [XGB35](https://github.com/listyque/xgb35-firmware/blob/main/docs/hardware.ru.md) | [Project X](https://github.com/listyque/OpenATM-ProjectX/blob/main/docs/hardware.ru.md) |
| --- | --- | --- |
| SoC | Actions ATM7051H | Actions ATM7051H |
| CPU | 4 × Cortex-A5 · ARMv7-A | 4 × Cortex-A5 · ARMv7-A |
| GPU | PowerVR SGX540 | PowerVR SGX540 |
| CPU / GPU в тесте LCD | 900 / 360 МГц | 900 / 360 МГц |
| DDR3 | 256 МиБ · SK hynix | 256 МиБ · Nanya |
| NAND | 8 ГиБ · Micron | 8 ГиБ · Micron |
| LCD | 3,5″ · **480 × 320** · 3:2 | 4,3″ · **800 × 480** · 5:3 |
| Плата и фотографии | [XGB35 V2.0](https://github.com/listyque/xgb35-firmware/blob/main/docs/hardware.ru.md) | [Project X · 7051-055](https://github.com/listyque/OpenATM-ProjectX/blob/main/docs/hardware.ru.md) |

## Каталоги

| Коллекция | Что внутри |
| --- | --- |
| **[Эмуляторы](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/README.ru.md)** | PlayStation, Nintendo 64, PSP и GameCube. Замеры на реальных приставках. |
| **[Порты игр](https://github.com/listyque/OpenATM-Game-Ports/blob/main/README.ru.md)** | Нативные порты движков, необходимые данные игр и управление. |

## Ветки Linux

| Ветка | Направление | Публикация |
| --- | --- | --- |
| [Linux 3.x](https://github.com/listyque/OpenATM/tree/linux-3.x) | Классическое ядро и PowerVR SGX540 | Исходники порта |
| [Linux 7.x + Mesa](https://github.com/listyque/OpenATM/tree/linux-7.x-mesa) | Новое ядро и графика Mesa | Исходники порта |

[Исходники XGB35](https://github.com/listyque/xgb35-firmware/tree/openatm) · Загрузочные образы в эти ветки не входят.
