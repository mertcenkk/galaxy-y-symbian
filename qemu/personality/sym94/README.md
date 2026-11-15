# Personality `sym94` (local copy)

Upstream: qembian `personalities/sym94`. Registry id **3**.

S60 5th Edition (Nokia 5800 RM-356, Nokia X6) user-side exec numbering
on the EPL kernel: insert `TimeNowSecure` as S45, shift later slow
calls by +1, append SEE..SF2.

`exec.map` is copied from qembian so this tree can validate the map
offline. When cloning qembian, prefer upstream if they differ.
