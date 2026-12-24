# TinyUSB 0.21.0, vendored

The part of <https://github.com/hathach/tinyusb>, tag `0.21.0` (commit
`dae3f9a366bfcddbf9dcf1b48d7500286a849539`), that a USB network adapter
(CDC-NCM) on an STM32F4 needs. Licence: MIT, `LICENSE`.

One change to 0.21.0, TinyUSB's own, from after the release: pull request
[3914](https://github.com/hathach/tinyusb/pull/3914) (commit
`7b787daa2ae461d7fdd01a6367be51e0e025b5db`) in `src/class/net/ncm_device.c`.
Without it Windows 11 refuses the device (`docs/usb.md`, "Windows"). The next
release should have it.

Used by `src/target/usb.cpp`, with the settings in
`src/target/config/tusb_config.h`. To update: replace the files and this
table, build without warnings, and try it on a PC.

| File | SHA-256 |
|---|---|
| `src/class/cdc/cdc.h` | `40bfcfda287a7556d31e0a6ea607b9b4340be32436c3af0099b08ece6e853312` |
| `src/class/net/ncm.h` | `5a0c5298baf6751e042c1d623b7672aa8c676b963ae91c17e3c22dc2cce03c8c` |
| `src/class/net/ncm_device.c` | `62b1175da8e22e7da3564c4e0c9f84736d0cbf98dcd07b90546ea2314723ae7c` |
| `src/class/net/ncm_device.c.orig` | `7a73d088e40a32064d4142a78dfb72745e01c04b7abdfb6fed4392bdcdc3e30b` |
| `src/class/net/net_device.h` | `b37e93501274f620f6a6bc23f7e68ff5e04a496fea6439655ecdd51e256f15e9` |
| `src/common/tusb_common.h` | `a664fab5d2c3c635f64eca7a379e76934cb3ba6969b99260064946573e5396b1` |
| `src/common/tusb_compiler.h` | `7f726abb8a3de111f55d95de60d6f9607d3464eb52b7780f37b1e10dae19ecfc` |
| `src/common/tusb_debug.h` | `25c5e7f4ca87daa1619b0dc7042de641092a8f5970b6138f31a4d090b47a25be` |
| `src/common/tusb_fifo.c` | `d87e25d3329244226f3b794882e89898ac5fe20e04568a7750f4aff154f871ac` |
| `src/common/tusb_fifo.h` | `6d4af6262d85a13a38d7e211419c0491e78bc076e6d7c5bba38613c011bf8166` |
| `src/common/tusb_mcu.h` | `ef584be007e78926dac89863b87e1e2bdd0358d9a89ed68c433f9f57ab1dd953` |
| `src/common/tusb_private.h` | `6216aa425618d3c88ff57c0d2d29caace1b59bad1c361627a9a7401e4994fa97` |
| `src/common/tusb_types.h` | `cb6f1d329629fe7a91a2509d991878298070d203d804eab7f90a260de1c977a4` |
| `src/common/tusb_verify.h` | `061205bd8a55fd7134436bef64147100769a4ee4f15cef123f3b513c62b57514` |
| `src/device/dcd.h` | `baf785f2d5d8e3f74bd6d6a04559fc606d341983aad35aa08e168b452c2750db` |
| `src/device/usbd.c` | `38de54351d81878e6543f2b022d0c39f45d28c8f0888491796398dec45e727be` |
| `src/device/usbd.h` | `48040a0ea812b5f099bab557c81aa83fb9386d7eb2dfd814b1eba9aa2468b298` |
| `src/device/usbd_pvt.h` | `3d3bae6a54ac6d677a2fdae156665c760a7f22f7651b34cfaa4460a585964db9` |
| `src/osal/osal.h` | `c9bd3d35f7436c47287bc481041f9af6aeec605f1e0291e3a76bd95bfc04f4d9` |
| `src/osal/osal_none.h` | `d6eed8e3a3c7a25fc7d57bdded71ce2f56aa82564d7a1dd07cba525239bc1b8f` |
| `src/portable/synopsys/dwc2/dcd_dwc2.c` | `96e6a20e599f97fc9fa057e672612977f5732465911988df7cbeccdd9028dcb7` |
| `src/portable/synopsys/dwc2/dwc2_common.c` | `3971bcb1b0fd639dad056dab97a2671aa430a5892347938427a11d864679559b` |
| `src/portable/synopsys/dwc2/dwc2_common.h` | `1bbfe05848a9de8275fc8650176c847a89f5b5d550556f7f47085e1ce31af637` |
| `src/portable/synopsys/dwc2/dwc2_stm32.h` | `9c6f7e6e092c514b42885f1b54ec2e2e7504553f02b6b5ba2821203b6e6dd631` |
| `src/portable/synopsys/dwc2/dwc2_type.h` | `d26e86d39ef2fac05adb7d2ad7c53720b144ec3c32f3501b8d6c3975e62ea567` |
| `src/tusb.c` | `b5f0e8ca00ba6e63914583f7b4711c540a125c261b261216f89e5136fda2ac6f` |
| `src/tusb.h` | `115100fbffe8984964a321e477720a5586db7776ac832ca81749c89cc08183bb` |
| `src/tusb_option.h` | `452216f8caa674e6987f7565186dc100d02a177f3a655c7cb6e506e68e0ee67f` |
