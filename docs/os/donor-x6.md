# Nokia X6 donor (primary)

Obtain firmware only from a device you own or from Nokia/Microsoft
packages you are licensed to use. Do not add dumps to git.

Typical X6 variants:

- RM-559 (X6 16 GB)
- RM-627 (X6 8 GB / some 16 GB SKUs)

Expected pieces after unpacking an `.fpsx` / JAF / Phoenix extract:

- CORE (ROM + EKA2 + EUSER)
- ROFS2 (resource / language)
- ROFS3 (operator / UDA)

`python qemu/compose.py --donor x6` refuses to run until
`rom/donor/x6/` contains CORE + at least one ROFS and
`rom/donor/manifest.json` lists SHA-256.

If X6 files are unavailable, use RM-356 5800 (already in the qembian
device matrix, `sym94`). Capacitive vs resistive is a digitiser issue,
not a kernel issue.
