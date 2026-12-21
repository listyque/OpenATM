![OpenATM](cover.png)

**EN** · [Русский](README.ru.md)

[OpenATM](https://github.com/listyque/OpenATM)　 · 　[Project X](https://github.com/listyque/OpenATM-ProjectX)　 · 　[XGB35](https://github.com/listyque/xgb35-firmware)　 · 　[Native Emulators](https://github.com/listyque/OpenATM-Native-Emulators)　 · 　[Game Ports](https://github.com/listyque/OpenATM-Game-Ports)

---

## Linux 7.3.3 and Mesa

[SGX540 patch](sgx540.patch) · [XGB35 integration](ports/xgb35/) · [Platform sources](support/) · [KMS and EGL](include/openatm-kms-egl.h)

The patch covers DRM, Mesa and the open SGX microkernel. Apply it in a clean [powervr_sgx checkout](https://github.com/The1TrueJoe/powervr_sgx/tree/90091281c91c647acf70978515b95ebb3d50e1ed) at the revision below. The support directories preserve the origins of drivers reused for Linux 7.3.3. The board directory also contains optional experiments, not a series to apply wholesale. Hardware bring-up is ongoing.

```sh
git checkout 90091281c91c647acf70978515b95ebb3d50e1ed
git apply --check /path/to/sgx540.patch
git apply /path/to/sgx540.patch
```

[OpenATM](https://github.com/listyque/OpenATM/tree/main)
