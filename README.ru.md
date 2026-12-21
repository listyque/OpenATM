![OpenATM](cover.png)

[English](README.md) · **RU**

[OpenATM](https://github.com/listyque/OpenATM/blob/main/README.ru.md)　 · 　[Project X](https://github.com/listyque/OpenATM-ProjectX/blob/main/README.ru.md)　 · 　[XGB35](https://github.com/listyque/xgb35-firmware)　 · 　[Эмуляторы](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/README.ru.md)　 · 　[Порты игр](https://github.com/listyque/OpenATM-Game-Ports/blob/main/README.ru.md)

---

## Linux 7.3.3 и Mesa

[Патч SGX540](sgx540.patch) · [Интеграция XGB35](ports/xgb35/) · [Платформенный код](support/) · [KMS и EGL](include/openatm-kms-egl.h)

Патч затрагивает DRM, Mesa и открытое микроядро SGX. Для применения нужен чистый [репозиторий powervr_sgx](https://github.com/The1TrueJoe/powervr_sgx/tree/90091281c91c647acf70978515b95ebb3d50e1ed) на указанной ниже ревизии. Каталоги support отражают происхождение драйверов, адаптированных для Linux 7.3.3. В каталоге платы есть альтернативные патчи, применять их все подряд нельзя. Разработка продолжается.

```sh
git checkout 90091281c91c647acf70978515b95ebb3d50e1ed
git apply --check /path/to/sgx540.patch
git apply /path/to/sgx540.patch
```

[OpenATM](https://github.com/listyque/OpenATM/tree/main)
