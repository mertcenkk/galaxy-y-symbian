#!/system/bin/sh
# Native AUDVOC poly-ringer loudspeaker test from a fresh CWM boot (no ALSA, no DSP/modem),
# following Linux's AUDDRV_EnableHWOutput(AUDDRV_RINGTONE_OUTPUT) order:
#   1. PR path setup + PLYEN=1 (with PCOMPMOD=1 IIR mode, 48 kHz -> 0x1405) FIRST
#   2. Filters & MPM biquads + mixer gains + MPM DGAs AFTER PLYEN=1 (digital HW enabled)
#   3. Analog DAC clocks/ANACR0/APRR + MAX8986 audio amp (I2C1 slave 0x4D)
#   4. Unmute PR slope gains -> CPU-fed 1 kHz sine via audtone
# Usage: sh cwm-audtest.sh [secs] [biquad_file] [biquad_cfg_hex]
K=/sbin/kexec_stub
[ -x "$K" ] || K=/tmp/kexec_stub
p()  { echo "$1 <- $2: $($K poke $1 $2)"; }
ph() { echo "$1 <- $2: $($K pokeh $1 $2)"; }
amp() { echo "amp $1 <- $2: $($K i2cset 0 4d $1 $2)"; }
SECS=${1:-3}
BQFILE=${2:-/tmp/bq-mode4.bin}
BQCFG=${3:-881}

p 0x3040002c 0xacce5504                 # TL3R: ARM access to the DSP-side peripherals
ph 0x30800fde 0                         # no SDM dithe
ph 0x30800f5c 0x0004                    # AIR_R: CCR_TONE=1 (Fs/2 suppression + shuffler)
ph 0x30800f66 0x000a                    # PLRCH: L=L, R=R
ph 0x30800ff0 0x000c                    # mixer DAC1 <- PL|PR
ph 0x30800f70 0xa000; ph 0x30800f72 0xa000  # mute PR slope gains
ph 0x30800f74 0x0400; ph 0x30800f76 0x0400

# 1. PR path: select IIR (PCOMPMOD=1), clear FIFOs, thresholds, 48 kHz + PLYEN=1 (0x1405)
ph 0x30800f60 0x0004
ph 0x30800f62 0x8000; ph 0x30800f62 0; ph 0x30800f62 0x80; ph 0x30800f62 0; ph 0x30800f62 0x4041
ph 0x30800f60 0x1405

# 2. AFTER PLYEN=1 (digital HW enabled): load PR IIR, PR EQ, mixer biquads, mixer gains, MPM DGAs
for t in "f90 f92 2000" "f88 f8a 1000"; do
  set -- $t
  $K pokeh 0x30800$1 0 >/dev/null
  i=0; while [ $i -lt 25 ]; do
    if [ $((i % 5)) -eq 4 ]; then $K pokeh 0x30800$2 0x$3 >/dev/null; else $K pokeh 0x30800$2 0 >/dev/null; fi
    i=$((i + 1)); done
done
$K biquadload "$BQFILE" "$BQCFG"
for n in 0 1 2 3; do
  ph 0x30800ff2 $n; ph 0x30800ff4 0x1fc6
done
for i in 0 1 2 3; do
  ph 0x30800ffa $i; ph 0x30800ffc 0; ph 0x30800ffe 0
done
echo "--- verify MPM regs after load (expect F9A=00f0, FF6=c880):"
$K peekh 0x30800f40 | grep -E "0x30800f(60|98|f4)"

# 3. Analog loudspeaker DAC + MAX8986 amp (I2C1 slave 0x4D)
c=$($K peek 0x08140140 | head -n 1 | sed "s/.*= *//"); p 0x08140140 $(printf 0x%x $((c & ~0x21)))
p 0x08880084 0xc0000180; p 0x0888008c 0x00012400
p 0x08880080 0x240020ff; p 0x08880080 0x240020d4
ph 0x30800f5e 0x0080
sleep 1
r3=$($K i2cdump 0 4d 4 | sed -n "s/^0x00000003 = //p"); amp 3 $(printf 0x%x $((r3 | 0xc0)))
amp 9 1; amp 1 48; amp 2 2; amp 0 90; amp 5 21; amp 8 90

# 4. Unmute and play
ph 0x30800f70 0x81ff; ph 0x30800f72 0x81ff
echo "--- playing ${SECS}s ($BQFILE cfg=0x$BQCFG)"
$K audtone $SECS 5

# 5. Mute and power down speaker amp
ph 0x30800f70 0xa000; ph 0x30800f72 0xa000
amp 8 0
ph 0x30800f5e 0
p 0x08880080 0x240020ff

