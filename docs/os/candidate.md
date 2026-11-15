# OS lock: S60 5th Edition (Symbian OS 9.4)

This file is the product decision. Do not start Belle or EKA1 work.

## Winner

**S60 5th Edition / Symbian^1**, kernel era EKA2, user-side Avkon 5.0
touch. Instruction set ARMv5TE/ARMv6. Matches ARM1136.

Reasons versus the S5360:

- 832 MHz / ~290 MB RAM beats every 5th Edition Nokia (434 MHz / 128 MB).
- Capacitive panel + Home/Menu/Back/volume is a 5th Edition phone, not
  a 3rd Edition keypad.
- Open `kernelhwsrv` plus qembian `sym94` personality already map 9.4
  exec numbers onto the EPL kernel.
- `.sis` / Java ME catalog is the largest useful one.

## Donors

| Priority | Device | Product | Personality | Screen | Notes |
|---|---|---|---|---|---|
| 1 | Nokia X6 | RM-559 / RM-627 | `sym94` | 360×640 capacitive | Same input model as GT-S5360 |
| 2 | Nokia 5800 | RM-356 | `sym94` | 360×640 resistive | qembian already boots home screen |
| fallback | Nokia C5-00 / N95 | RM-321 / RM-320 | `sym92` | **240×320** | Keypad UI; use only if Avkon 5 will not layout at QVGA |

Place legally obtained flash under `rom/donor/<product>/`. SHA-256 for
the 5800 set that qembian tested:

| File | SHA-256 |
|---|---|
| `RM-356_31.0.101_prd.core.C00` | `bffaa4b9fb0e727934aa1ffb55ed48f98403f767227f4c746dc27cfe5ea834fb` |
| `RM-356_31.0.101_prd.rofs2.V05` | `671054fe238ca5634b493f898ad1e415760c5b3b0fdc148c67af61c3fcb23812` |
| `RM-356_31.0.101_C01_prd.rofs3.fpsx` | `1ce5ca18b5f923b64d10318a52fc61999e338f525d781692ea5611fff7407c1e` |

X6 dumps are not shipped here. Record hashes in
`rom/donor/manifest.json` after you own the files (`tools/lock_donor.py`).

## Rejected

- **Anna / Belle / Nokia 500–603**: ARM11 exists, but nHD + Qt/OpenVG
  RAM and SGX, not VideoCore. Nokia 603 BCM2165x is a cousin, not this
  LCDC.
- **EKA1 / S60 2nd / UIQ**: no useful kernel tree.
- **Symbian Foundation source as the product UI**: middleware gaps;
  Avkon is the donor ROM, kernel is EPL.

## Screen policy

HAL reports **240×320**, 12 bpp/16 bpp. First picture may software-scale
360×640 (hosted compositor). Native QVGA Avkon resource pack is the
real target (`variant-totoro/avkon-qvga.md`).
