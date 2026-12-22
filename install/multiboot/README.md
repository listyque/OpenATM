# OpenATM Multiboot · ARMv7

**RU** · Компонент для сборщиков систем. Для Windows нужны Python 3.11+, WSL с Linux и Zig 0.15.2 в PATH внутри Linux. Запустите Build-Multiboot.cmd. Дистрибутив можно выбрать аргументом, например `Build-Multiboot.cmd Ubuntu`. В Linux выполните `python3 build.py`. Новые архивы находятся в соседнем каталоге downloads.

В комплект входят два варианта меню для интеграции как /bin/openatmshell в совместимой сборке OpenATM. Сверьте коды launcher.targets с init для своей платы и проверьте сборку в RAM до любых изменений загрузки. Копирование одного файла на microSD не добавляет загрузчик. Запись в NAND не выполняется.

**EN** · System integration component. On Windows install Python 3.11+, WSL Linux and Zig 0.15.2 on the Linux PATH. Run Build-Multiboot.cmd or specify the distribution with `Build-Multiboot.cmd Ubuntu`. On Linux run `python3 build.py`. Find archives in the sibling downloads directory.

Integrate the matching executable as /bin/openatmshell in a compatible OpenATM build. Check launcher.targets exit codes against the init script for your board. Test in RAM before any boot changes. Copying the binary to microSD alone cannot make a bootable card. The build performs no NAND writes.

## Sources

OpenATM linux-3.x 00d5e20 with current menu preferences, bindings, board definitions and build headers from the OpenATM workspace. The included sources and board JSON files define this exact build. Linux VGA font data is under GPL-2.0. Roboto notices are included in the font headers. The SD archive contains only two translation tables and twelve palettes. No drivers, bootloader, kernel, recovery partitions or user settings are included.
