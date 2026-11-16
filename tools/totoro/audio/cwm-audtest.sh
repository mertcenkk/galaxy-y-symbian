#!/system/bin/sh
# The Symbian audio test (baseport/totoro/specific/totoro_audio.cpp) step by step from CWM, with
# /tmp/kexec_stub poke/pokeh/i2cset, then a CPU-fed 1 kHz tone (audtone). Usage: sh cwm-audtest.sh [secs]
K=/tmp/kexec_stub
A=0x308       # AUDVOC page 0x30800000: registers are $A + 3 hex digits
p()  { echo "$1 <- $2: $($K poke $1 $2)"; }
ph() { echo "$1 <- $2: $($K pokeh $1 $2)"; }
amp() { echo "amp $1 <- $2: $($K i2cset 0 4d $1 $2)"; }
SECS=${1:-3}

p 0x3040002c 0xacce5504                 # TL3R: ARM access to the DSP-side peripherals
ph 0x30800fde 0                         # no SDM dither
ph 0x30800f66 0x000a                    # PLRCH
ph 0x30800ff0 0x000c                    # mixer DAC1 <- PL|PR
ph 0x30800f70 0xa000; ph 0x30800f72 0xa000
# identity PR IIR (unity 0x2000) and PR EQ (unity 0x1000)
for t in "f90 f92 2000" "f88 f8a 1000"; do
  set -- $t
  $K pokeh 0x30800$1 0 >/dev/null
  i=0; while [ $i -lt 25 ]; do
    if [ $((i % 5)) -eq 4 ]; then $K pokeh 0x30800$2 0x$3 >/dev/null; else $K pokeh 0x30800$2 0 >/dev/null; fi
    i=$((i + 1)); done
done
# mixer biquads: Linux's order (BIQUAD_CFG 0x0881 for the 4 mixers, then 4x60 coefficient words) with the DAC
# clock still off; 0 biquads (BIQUAD_CFG 0) silences the output
$K biquadload /tmp/bq-mode4.bin 881
for n in 0 1 2 3; do
  ph 0x30800ff2 $n; ph 0x30800ff4 0x1fc6
done
ph 0x30800f74 0x0400; ph 0x30800f76 0x0400
c=$($K peek 0x08140140 | head -n 1 | sed "s/.*= *//"); p 0x08140140 $(printf 0x%x $((c & ~0x21)))
p 0x08880084 0xc0000180; p 0x0888008c 0x00012400
p 0x08880080 0x240020ff; p 0x08880080 0x240020d4
ph 0x30800f5e 0x0080
sleep 1
r3=$($K i2cdump 0 4d 4 | sed -n "s/^0x00000003 = //p"); amp 3 $(printf 0x%x $((r3 | 0xc0)))
amp 9 1; amp 1 48; amp 2 2; amp 0 90; amp 5 21; amp 8 90
# beep: PR path off, FIFOs cleared, thresholds, 48 kHz + PLYEN, then the MPM DGAs (reset by PLYEN 0)
ph 0x30800f60 0; ph 0x30800f62 0x8000; ph 0x30800f62 0; ph 0x30800f62 0x80; ph 0x30800f62 0; ph 0x30800f62 0x4041
ph 0x30800f60 0x1401
for i in 0 1 2 3; do ph 0x30800ffa $i; ph 0x30800ffc 0; ph 0x30800ffe 0; done
ph 0x30800f70 0x81ff; ph 0x30800f72 0x81ff
echo "--- playing ${SECS}s"
$K audtone $SECS 5
