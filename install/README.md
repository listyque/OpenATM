**English** · [Русский](README.ru.md)

# OpenATM · installation and recovery

| ![Boot menu](../showcase/media/glacier-dark.png) | ![Platforms](../showcase/media/00-orchid.png) |
| --- | --- |
| Multiboot selects the system | Retro Launcher starts games |

Both captures show Project X. The XGB35 layout differs.

| Current setup | Start here |
| --- | --- |
| Stock handheld or blank card | [XGB35](#xgb35) · [Project X](#project-x) |
| OpenATM already runs | [Languages and palettes](#microsd) · [NES, N64 and PSX cores](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/INSTALL.md) |
| SuperX or Onion with RetroArch | [FCEUmm for glibc](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/INSTALL.md) |
| Building a firmware image | [Multiboot integration](#multiboot) |

<a id="sd-preview"></a>

## OpenATM SD · Preview 1

After installation · **[35 cores · 52 systems](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/INSTALL.md)　·　[6 game ports](https://github.com/listyque/OpenATM-Game-Ports/blob/main/README.md)**

> [!WARNING]
> **Experimental build for 256 MiB units.** Installation and rollback passed ARM QEMU tests. Physical cold boot remains unverified. Stock recovery writes the beginning of UPGRADE before model checks. Keep an independent recovery path even if your version matches.

| Device | Stock version | Download |
| --- | --- | --- |
| [Project X](https://github.com/listyque/OpenATM-ProjectX/releases/tag/openatm-sd-preview-1) | 2.0.00.250902.1444 | [update.zip · 473 MB](https://github.com/listyque/OpenATM-ProjectX/releases/download/openatm-sd-preview-1/update.zip) |
| [XGB35](https://github.com/listyque/xgb35-firmware/releases/tag/openatm-sd-preview-1) | 2.0.00.240519.1725 | [update.zip · 468 MB](https://github.com/listyque/xgb35-firmware/releases/download/openatm-sd-preview-1/update.zip) |

1. Copy **one** matching `update.zip` to the root of an empty 16 GB or larger MBR microSD with a FAT32 first partition. Keep the name and leave the file intact.
2. Insert with power off, connect power and start. Accept the update if prompted.
3. Leave the card inserted and power connected through restart. Seven partitions are backed up to `atm-setup/backup`. Keep that directory private.

**Return to stock.** Power off and remove the card. To remove the selector after installation, copy your own unit’s `restore/update.zip` to the root of an empty FAT32 card and apply it. This restores your MISC and a factory UPGRADE template. Previous UPGRADE changes are lost.

XGB35 uses a RAM menu without production UBI services. Project X includes PowerVR drivers. The ADB daemon and Wi-Fi firmware are omitted. The separate procedures below are optional alternatives.

## XGB35

1. Check your [board, display and NAND](https://github.com/listyque/xgb35-firmware/blob/main/docs/hardware.md). The reference unit uses LLW7051-057-MAIN-BOARD V2.0 dated 2022-07-19 and an XXL03518B panel. Stop if your hardware differs.
2. Back up the entire original card. Before modifying internal storage use the [ADFU guide](https://github.com/listyque/xgb35-firmware/blob/main/recovery/adfu/README.md) to create and verify your own device backup. The recovery kit is for diagnosis and restoration.
3. The [separate-card installer](https://github.com/listyque/xgb35-firmware/blob/main/multiboot/README.md) requires a RAM boot, ADB, a local boot image, Alpine and matching 480 × 320 SYSTEM and RES files. Stop if you lack any of these inputs. The menu ZIP does not supply them.
4. To check inputs offline from the installer directory run `python install_sd.py --inputs "D:\build-artifacts"`. Stop on any mismatch. The installation stage in the linked guide **erases the card**. Use a spare card. Avoid the recovery package with a 1024 × 600 display profile.
5. Power off, cold boot from the prepared card and check the display, **A** and **B**. If it fails, power off and restore the original card. This rolls back card changes only.

## Project X

The tested boot path uses stock U-Boot, MISC settings and a matched set of `openatm/boot/uImage`, `ramdisk.img` and `kernel.dtb`. The test installer depended on one unit's original partitions. Version 2.0.00.250902.1444 alone cannot establish compatibility. The earlier test image included proprietary PowerVR and Wi-Fi components.

* **First installation.** Keep the stock setup until a kit for your revision is available. The [board profile](https://github.com/listyque/OpenATM-ProjectX) is a build input. XGB35 packages are incompatible.
* **Existing OpenATM boot selector with stock fallback.** Leave `openatm/boot` and MISC intact when updating the data below. To check stock boot, power off and remove the card. MISC remains modified. Restore a verified card backup if booting with the card fails.
* **Firmware rollback.** Use verified backups of your own affected partitions and the matching build's procedure. Another unit's OTA may write incompatible MISC data. Do not run unidentified updates from the card root.

## microSD

[Download translations and 12 palettes](downloads/OpenATM-Languages-Palettes.zip) · [SHA-256](downloads/SHA256SUMS)

1. On a PC check `Get-FileHash .\OpenATM-Languages-Palettes.zip -Algorithm SHA256` against SHA256SUMS. Use an existing installation with an `openatm` directory.
2. Power off. Back up `openatm/config/palettes.tsv`, `openatm/languages/ru/multiboot.tsv` and `openatm/languages/en/multiboot.tsv`. Note any absent files.
3. Extract on the PC. Merge the `openatm` folder into the card root. Avoid a nested `openatm/openatm` directory. The package preserves language selection and startup settings.
4. Eject safely. Boot Multiboot and check Russian, English, light and dark themes. To roll back, restore your three files and remove only newly added files that were previously absent.

## Multiboot

[Project X](downloads/Multiboot-project-x.zip) · [XGB35](downloads/Multiboot-xgb35.zip) · [One-click build](multiboot/README.md) · [Checksums](downloads/SHA256SUMS)

Each ZIP includes the ARMv7 openatmshell menu and its sources. Both board profiles passed the built-in CPU test in ARM QEMU. Hardware boot tests of these builds are pending. Integration requires a compatible init. See [Linux 3.x](https://github.com/listyque/OpenATM/tree/linux-3.x) and [Linux 7.x with Mesa](https://github.com/listyque/OpenATM/tree/linux-7.x-mesa) for port sources.
