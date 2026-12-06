# plus_bootloader

The E-Ink 4 Plus 2nd-stage bootloader at 0x2000 (design/006 §9). IDF 6.1.1 environment required.

```
. ~/esp/esp-idf-v6.1/export.sh
tools/plus_bootloader/build.sh norollback /tmp/bl_nr    # reproduces ourbl_qio_0x2000.bin under the mask
tools/plus_bootloader/build.sh rollback   /tmp/bl_rb    # the rollback bootloader
tools/plus_bootloader/compare.py /tmp/bl_nr/bootloader.bin <ebook>/vendor/metalio-plus-stock/ourbl_qio_0x2000.bin
```

`compare.py` ignores the build date in `esp_bootloader_desc`, the checksum byte and the appended SHA-256.
Writing it to a device is design/006 §9.3 only.
