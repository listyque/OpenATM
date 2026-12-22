![OpenATM](cover.png)

**EN** · [Русский](README.ru.md)

[OpenATM](https://github.com/listyque/OpenATM)　 · 　[Project X](https://github.com/listyque/OpenATM-ProjectX)　 · 　[XGB35](https://github.com/listyque/xgb35-firmware)　 · 　[Native Emulators](https://github.com/listyque/OpenATM-Native-Emulators)　 · 　[Game Ports](https://github.com/listyque/OpenATM-Game-Ports)

---

# OpenATM

**[35 cores · 52 systems](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/INSTALL.md)　·　[6 game ports](https://github.com/listyque/OpenATM-Game-Ports/blob/main/README.md)**

**[OpenATM SD · Preview 1 — install and restore](https://github.com/listyque/OpenATM/blob/main/install/README.md#sd-preview)** · QEMU tested only, 256 MiB

**[Installation, updates and recovery](install/README.md)**

Linux for handheld consoles built around Actions ATM7051H. Start with your device for hardware notes, or browse the two software collections if you already run OpenATM.

## Interface in motion

| [Retro Launcher](showcase/README.md#launcher) | [Multiboot](showcase/README.md#multiboot) |
| --- | --- |
| [![Platform selection](showcase/media/00-orchid.png)](showcase/media/00-orchid.mp4) | [![Boot targets](showcase/media/glacier-light.png)](showcase/media/glacier-light.mp4) |

[Eight 16-second tours and twelve palettes](showcase/README.md) · Captured from the Project X LCD buffer.

## Choose a handheld

| Specification | [XGB35](https://github.com/listyque/xgb35-firmware/blob/main/docs/hardware.md) | [Project X](https://github.com/listyque/OpenATM-ProjectX/blob/main/docs/hardware.md) |
| --- | --- | --- |
| SoC | Actions ATM7051H | Actions ATM7051H |
| CPU | 4 × Cortex-A5 · ARMv7-A | 4 × Cortex-A5 · ARMv7-A |
| GPU | PowerVR SGX540 | PowerVR SGX540 |
| CPU / GPU during LCD test | 900 / 360 MHz | 900 / 360 MHz |
| DDR3 | 256 MiB · SK hynix | 256 MiB · Nanya |
| NAND | 8 GiB · Micron | 8 GiB · Micron |
| LCD | 3.5″ · **480 × 320** · 3:2 | 4.3″ · **800 × 480** · 5:3 |
| Board and photos | [XGB35 V2.0](https://github.com/listyque/xgb35-firmware/blob/main/docs/hardware.md) | [Project X · 7051-055](https://github.com/listyque/OpenATM-ProjectX/blob/main/docs/hardware.md) |

## Browse software

| Collection | Inside |
| --- | --- |
| **[Native Emulators](https://github.com/listyque/OpenATM-Native-Emulators)** | PlayStation, Nintendo 64, PSP and GameCube. Includes on-device performance notes. |
| **[Game Ports](https://github.com/listyque/OpenATM-Game-Ports)** | Native engine ports, required game data and handheld controls. |

## Linux source tracks

| Branch | Focus | Publication |
| --- | --- | --- |
| [Linux 3.x](https://github.com/listyque/OpenATM/tree/linux-3.x) | Legacy kernel and PowerVR SGX540 | Port sources |
| [Linux 7.x + Mesa](https://github.com/listyque/OpenATM/tree/linux-7.x-mesa) | Newer kernel and Mesa graphics | Port sources |

[XGB35 board sources](https://github.com/listyque/xgb35-firmware/tree/openatm) · Boot images are separate from the source branches.
