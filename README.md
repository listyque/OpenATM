![OpenATM](cover.png)

**EN** · [Русский](README.ru.md)

[OpenATM](https://github.com/listyque/OpenATM)　 · 　[Project X](https://github.com/listyque/OpenATM-ProjectX)　 · 　[XGB35](https://github.com/listyque/xgb35-firmware)　 · 　[Native Emulators](https://github.com/listyque/OpenATM-Native-Emulators)　 · 　[Game Ports](https://github.com/listyque/OpenATM-Game-Ports)

---

## Linux 3.10.52 integration

* [Kernel port](kernel/3.10.52/) — SoC drivers, display, input, audio, memory and integration patches.
* [Kernel modules](kernel-modules/) — Actions USB host integration.
* [Userspace](userspace/) — LCD shell, menu helpers and panel initialization.
* [Shared headers](include/) — board selection and application interfaces.

Snapshot 3b39ddb. The base kernel, generated headers, firmware, vendor libraries and boot images are separate. The USB gadget uses a generic example identifier.

[OpenATM](https://github.com/listyque/OpenATM/tree/main)
