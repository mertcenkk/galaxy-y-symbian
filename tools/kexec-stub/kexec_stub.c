/*
 * kexec_stub: boot a raw native payload on the running Galaxy Y Linux
 * (CM11 / CWM kernel, CONFIG_KEXEC=y) without writing anything to NAND.
 *
 *   kexec_stub load <boot_stub.bin>   stage the image (harmless)
 *   kexec_stub unload                 drop a staged image
 *   kexec_stub exec                   sync, then jump into the staged image
 *
 * After "exec" Linux is gone until the next power cycle; pulling the
 * battery boots the untouched boot partition (Android or CWM) again.
 *
 * Freestanding ARM EABI Linux program: raw syscalls, no libc, so it builds
 * with arm-none-eabi-gcc. Original code (MIT).
 */

typedef unsigned long  ulong;
typedef unsigned int   size_t;

#define NR_exit        1
#define NR_read        3
#define NR_write       4
#define NR_open        5
#define NR_close       6
#define NR_sync        36
#define NR_ioctl       54
#define NR_munmap      91
#define NR_clock_gettime 263
#define NR_reboot      88
#define NR_kexec_load  347

#define LOAD_ADDR      0x81608000ul   /* zreladdr: link.ld */
#define PAGE           4096ul
#define MAX_IMAGE      (256u * 1024u)

#define LINUX_REBOOT_MAGIC1      0xfee1deadul
#define LINUX_REBOOT_MAGIC2      672274793ul
#define LINUX_REBOOT_CMD_KEXEC   0x45584543ul

struct kexec_segment {
    const void *buf;
    size_t bufsz;
    ulong mem;
    size_t memsz;
};

static long sys4(long n, long a, long b, long c, long d)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r7)
                     : "memory");
    return r0;
}

#define NR_mmap2       192
#define CRUMB_ADDR     0x28005000ul   /* BCM_CRUMB_ADDR in bcm21553.h */
#define CRUMB_WORDS    48

static long sys6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

static unsigned char image[MAX_IMAGE] __attribute__((aligned(4096)));
static struct kexec_segment seg;

/*
 * Chain load (EKA2): segment 0 = boot stub at LOAD_ADDR, segment 1 = a
 * descriptor page at CHAIN_DESC_ADDR, segment 2 = the Symbian ROM image at
 * CHAIN_ROM_ADDR. The stub sees the descriptor and jumps to the ROM.
 * Must match BCM_CHAIN_* in assp-bcm21553/include/bcm21553.h.
 */
#define CHAIN_DESC_ADDR  0x816FF000ul
#define CHAIN_ROM_ADDR   0x81800000ul
#define CHAIN_ROM_MAX    (64ul * 1024ul * 1024ul)
#define CHAIN_CONFIG_OFF 0x100ul       /* board config string, BCM_CHAIN_CONFIG_OFF */
#define CHAIN_CONFIG_MAX 0x400ul
#define CHAIN_MAGIC      0x314E4843ul   /* "CHN1" */

/* Log ring in scratch RAM: must match BCM_LOG_* in bcm21553.h. */
#define LOG_HDR_ADDR     0x28005100ul
#define LOG_DATA_ADDR    0x28001000ul
#define LOG_SIZE         0x2000ul
#define LOG_MAGIC        0x31474F4Cul   /* "LOG1" */

static unsigned int chain_desc[1024] __attribute__((aligned(4096)));
static struct kexec_segment segs[3];

static size_t slen(const char *s)
{
    size_t n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static void say(const char *s)
{
    sys4(NR_write, 1, (long)s, (long)slen(s), 0);
}

static void say_num(long v)
{
    char buf[16];
    int i = 15;
    int neg = v < 0;
    ulong u = neg ? (ulong)-v : (ulong)v;

    buf[i] = 0;
    do {
        buf[--i] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u && i > 1);
    if (neg) {
        buf[--i] = '-';
    }
    say(&buf[i]);
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int do_load(const char *path)
{
    long fd = sys4(NR_open, (long)path, 0 /* O_RDONLY */, 0, 0);
    long n, total = 0;
    long r;

    if (fd < 0) {
        say("open failed: ");
        say_num(fd);
        say("\n");
        return 1;
    }
    while ((n = sys4(NR_read, fd, (long)(image + total),
                     (long)(MAX_IMAGE - total), 0)) > 0) {
        total += n;
        if (total == (long)MAX_IMAGE) {
            say("image too large\n");
            return 1;
        }
    }
    sys4(NR_close, fd, 0, 0, 0);
    if (n < 0 || total < 0x30) {
        say("read failed\n");
        return 1;
    }
    if (*(unsigned int *)(image + 0x24) != 0x016F2818u ||
        *(unsigned int *)(image + 0x28) != LOAD_ADDR) {
        say("not a boot_stub image (zImage magic / start mismatch)\n");
        return 1;
    }

    seg.buf = image;
    seg.bufsz = (size_t)total;
    seg.mem = LOAD_ADDR;
    seg.memsz = (size_t)(((ulong)total + PAGE - 1) & ~(PAGE - 1));

    r = sys4(NR_kexec_load, (long)LOAD_ADDR, 1, (long)&seg, 0);
    if (r != 0) {
        say("kexec_load failed: ");
        say_num(r);
        say("\n");
        return 1;
    }
    say("staged ");
    say_num(total);
    say(" bytes at 0x81608000\n");
    return 0;
}

static int do_unload(void)
{
    long r = sys4(NR_kexec_load, 0, 0, 0, 0);
    say(r == 0 ? "unloaded\n" : "unload failed\n");
    return r != 0;
}

static int do_exec(void)
{
    long r;

    sys4(NR_sync, 0, 0, 0, 0);
    say("jumping to staged image\n");
    r = sys4(NR_reboot, (long)LINUX_REBOOT_MAGIC1, (long)LINUX_REBOOT_MAGIC2,
             (long)LINUX_REBOOT_CMD_KEXEC, 0);
    say("reboot(KEXEC) returned: ");
    say_num(r);
    say("  (nothing staged?)\n");
    return 1;
}

static void say_hex(ulong v)
{
    static const char hex[] = "0123456789abcdef";
    char buf[11];
    int i;

    buf[0] = '0';
    buf[1] = 'x';
    for (i = 0; i < 8; i++) {
        buf[2 + i] = hex[(v >> (28 - 4 * i)) & 0xFu];
    }
    buf[10] = 0;
    say(buf);
}

static ulong parse_hex(const char *s)
{
    ulong v = 0;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    for (; *s; s++) {
        char c = *s;
        v <<= 4;
        if (c >= '0' && c <= '9') {
            v |= (ulong)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v |= (ulong)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            v |= (ulong)(c - 'A' + 10);
        }
    }
    return v;
}

static int do_peek(ulong addr, int raw)
{
    static const char *names[CRUMB_WORDS] = {
        "magic", "stage", "flags", "ticks", "machine", "atags", "cpsr",
        "sctlr", "uart_lsr", "lcdc_cr", "lcdc_status", "gpt_csr",
        "uart_ucr", "uart_div", "uart_lsr_up", "sctlr_mmu",
        "irq_ticks", "irq_count", "irq_spurious", "last_spurious_irq",
        "svc_number", "svc_result", "fault_type", "fault_lr", "fault_spsr",
        "fault_fsr", "fault_far", "wdt_cr", "loops_uncached", "loops_cached",
        "sctlr_cache", "sd_err", "sd_ocr", "sd_rca", "sd_sectors",
        "sd_mbr", "sd_part_lba", "sd_fat_geom", "sd_fs_type_hi", "sd_fs_type_lo",
        "sd_root_entries", "sd_name0", "sd_name1", "sd_name2", "sd_read_ticks",
        "sd_caps", "sd_cid3", "sd_present"
    };
    long fd = sys4(NR_open, (long)"/dev/mem", 0x101000 /* O_RDONLY|O_SYNC */,
                   0, 0);
    volatile unsigned int *p;
    long m;
    int i;

    addr &= ~3ul;
    if ((addr & (PAGE - 1)) + CRUMB_WORDS * 4 > PAGE) {
        addr = (addr & ~(PAGE - 1)) + PAGE - CRUMB_WORDS * 4;
    }

    if (fd < 0) {
        say("open /dev/mem failed: ");
        say_num(fd);
        say("\n");
        return 1;
    }
    m = sys6(NR_mmap2, 0, (long)PAGE, 1 /* PROT_READ */, 1 /* MAP_SHARED */,
             fd, (long)((addr & ~(PAGE - 1)) >> 12));
    if (m < 0 && m > -4096) {
        say("mmap failed: ");
        say_num(m);
        say("\n");
        return 1;
    }
    p = (volatile unsigned int *)(m + (long)(addr & (PAGE - 1)));
    for (i = 0; i < CRUMB_WORDS; i++) {
        if (raw) {
            say_hex(addr + 4u * (ulong)i);
        } else {
            say(names[i]);
        }
        say(" = ");
        if (raw == 2) {
            /* byte read, as Linux UPIO_MEM 8250 ports need */
            say_hex(*(volatile unsigned char *)&p[i]);
        } else if (raw == 3) {
            /* two 16-bit reads (low, high halfword), as the AUDVOC control registers need */
            say_hex(((unsigned int)((volatile unsigned short *)&p[i])[1] << 16) |
                    ((volatile unsigned short *)&p[i])[0]);
        } else {
            say_hex(p[i]);
        }
        say("\n");
    }
    return 0;
}

/* read-only I2C register dump (Linux i2c-dev): i2cdump <bus> <hex addr> <hex count>; for each register a
 * one-byte write of its number, then a one-byte read. I2C_SLAVE_FORCE because a kernel driver owns the
 * device. Never writes a register value. */
static int do_i2cdump(const char *bus, ulong addr, ulong count)
{
    char path[16] = "/dev/i2c-";
    unsigned char reg, val;
    ulong i;
    long fd;

    path[9] = bus[0];
    path[10] = bus[1] >= '0' && bus[1] <= '9' ? bus[1] : 0;
    path[11] = 0;
    fd = sys4(NR_open, (long)path, 2 /* O_RDWR */, 0, 0);
    if (fd < 0) {
        say("open i2c failed\n");
        return 1;
    }
    if (sys4(NR_ioctl, fd, 0x0706 /* I2C_SLAVE_FORCE */, (long)addr, 0) < 0) {
        say("I2C_SLAVE_FORCE failed\n");
        return 1;
    }
    for (i = 0; i < count && i < 256; i++) {
        /* one combined transaction (repeated start): the MAX8986 forgets the register number at a STOP */
        struct { unsigned short addr, flags, len; unsigned char *buf; } msgs[2];
        struct { void *msgs; unsigned int n; } rdwr;
        reg = (unsigned char)i;
        msgs[0].addr = (unsigned short)addr; msgs[0].flags = 0; msgs[0].len = 1; msgs[0].buf = &reg;
        msgs[1].addr = (unsigned short)addr; msgs[1].flags = 1 /* I2C_M_RD */; msgs[1].len = 1; msgs[1].buf = &val;
        rdwr.msgs = msgs;
        rdwr.n = 2;
        say_hex(i);
        say(" = ");
        if (sys4(NR_ioctl, fd, 0x0707 /* I2C_RDWR */, (long)&rdwr, 0) != 2) {
            say("error\n");
            continue;
        }
        say_hex(val);
        say("\n");
    }
    sys4(NR_close, fd, 0, 0, 0);
    return 0;
}

/* indirect table dump (AUDVOC coefficient ports): coefdump <hex page phys> <hex addr reg off> <hex data reg off>
 * <hex data2 reg off or 0> <hex count>: for i in 0..count-1 writes i to the 16-bit address register, then
 * reads the 16-bit data register(s). Writes only the address pointer. */
/* i2cset <bus> <hexaddr> <hexreg> <hexval>: one register write (I2C_SLAVE_FORCE), then a read back.
 * Only for the audio amplifier (0x4D); the PMU core (0x08) stays read-only. */
static int do_i2cset(const char *bus, ulong addr, ulong reg, ulong value)
{
    char path[16] = "/dev/i2c-";
    unsigned char buf[2], r, val;
    struct { unsigned short addr, flags, len; unsigned char *buf; } msgs[2];
    struct { void *msgs; unsigned int n; } rdwr;
    long fd;

    if (addr == 0x08) {
        say("refused: PMU core is read-only\n");
        return 1;
    }
    path[9] = bus[0];
    path[10] = 0;
    fd = sys4(NR_open, (long)path, 2 /* O_RDWR */, 0, 0);
    if (fd < 0) {
        say("open i2c failed\n");
        return 1;
    }
    buf[0] = (unsigned char)reg;
    buf[1] = (unsigned char)value;
    msgs[0].addr = (unsigned short)addr; msgs[0].flags = 0; msgs[0].len = 2; msgs[0].buf = buf;
    rdwr.msgs = msgs;
    rdwr.n = 1;
    if (sys4(NR_ioctl, fd, 0x0707 /* I2C_RDWR */, (long)&rdwr, 0) != 1) {
        say("write error\n");
        sys4(NR_close, fd, 0, 0, 0);
        return 1;
    }
    r = (unsigned char)reg;
    msgs[0].len = 1; msgs[0].buf = &r;
    msgs[1].addr = (unsigned short)addr; msgs[1].flags = 1; msgs[1].len = 1; msgs[1].buf = &val;
    rdwr.n = 2;
    if (sys4(NR_ioctl, fd, 0x0707, (long)&rdwr, 0) == 2) {
        say_hex(val);
        say("\n");
    }
    sys4(NR_close, fd, 0, 0, 0);
    return 0;
}

/* alsatone <hex seconds> <hex rate>: the same sine through the kernel's ALSA driver (/dev/snd/pcmC0D0p,
 * raw ioctls: HW_PARAMS S16_LE stereo interleaved, PREPARE, WRITEI_FRAMES), for a state dump while
 * CWM's own audio driver plays. Layout of struct snd_pcm_hw_params for 32-bit ARM (604 bytes). */
struct snd_interval_k { unsigned int min, max, flags; };
struct snd_hw_params_k {
    unsigned int flags;
    unsigned int masks[8][8];
    struct snd_interval_k intervals[21];
    unsigned int rmask, cmask, info, msbits, rate_num, rate_den;
    unsigned long fifo_size;
    unsigned char reserved[64];
};
static int do_alsatone(ulong seconds, ulong rate)
{
    static const short quarter[13] = { 0, 1069, 2120, 3135, 4096, 4987, 5793, 6500, 7094, 7568, 7913, 8125, 8192 };
    static struct snd_hw_params_k hp;
    static short buf[2 * 960];
    struct { long result; void *buf; unsigned long frames; } x;
    ulong frames = seconds * rate, sent = 0;
    long fd, r;
    int i, phase = 0, period = (int)(rate / 1000);

    fd = sys4(NR_open, (long)"/dev/snd/pcmC0D0p", 2, 0, 0);
    if (fd < 0) {
        say("open pcm failed: ");
        say_num(fd);
        say("\n");
        return 1;
    }
    for (i = 0; i < 8; i++) {
        int j;
        for (j = 0; j < 8; j++) {
            hp.masks[i][j] = ~0u;
        }
    }
    for (i = 0; i < 21; i++) {
        hp.intervals[i].min = 0;
        hp.intervals[i].max = ~0u;
        hp.intervals[i].flags = 0;
    }
    for (i = 0; i < 8; i++) {
        hp.masks[0][i] = hp.masks[1][i] = hp.masks[2][i] = 0;
    }
    hp.masks[0][0] = 1u << 3;    /* RW_INTERLEAVED */
    hp.masks[1][0] = 1u << 2;    /* S16_LE */
    hp.masks[2][0] = 1u << 0;    /* STD */
    hp.intervals[10 - 8].min = hp.intervals[10 - 8].max = 2;
    hp.intervals[11 - 8].min = hp.intervals[11 - 8].max = (unsigned int)rate;
    hp.rmask = ~0u;
    r = sys4(NR_ioctl, fd, 0xC25C4111 /* HW_PARAMS */, (long)&hp, 0);
    say("hw_params ");
    say_num(r);
    say(" period ");
    say_num(hp.intervals[13 - 8].min);
    say(" buffer ");
    say_num(hp.intervals[17 - 8].min);
    say("\n");
    if (r < 0) {
        return 1;
    }
    r = sys4(NR_ioctl, fd, 0x4140 /* PREPARE */, 0, 0);
    if (r < 0) {
        say("prepare failed\n");
        return 1;
    }
    while (sent < frames) {
        for (i = 0; i < period; i++) {
            int q = phase % 24, v = q <= 12 ? quarter[q] : quarter[24 - q];
            buf[2 * i] = buf[2 * i + 1] = (short)(phase < 24 ? v : -v);
            phase = (phase + 1) % 48;
        }
        x.result = 0;
        x.buf = buf;
        x.frames = (unsigned long)period;
        r = sys4(NR_ioctl, fd, 0x400C4150 /* WRITEI_FRAMES */, (long)&x, 0);
        if (r < 0) {
            say("writei ");
            say_num(r);
            say(" after ");
            say_num((long)sent);
            say("\n");
            if (r == -32) {    /* EPIPE: underrun, prepare again */
                sys4(NR_ioctl, fd, 0x4140, 0, 0);
                continue;
            }
            return 1;
        }
        sent += (ulong)period;
    }
    sys4(NR_ioctl, fd, 0x4144 /* DRAIN */, 0, 0);
    sys4(NR_close, fd, 0, 0, 0);
    say("alsatone done\n");
    return 0;
}

/* memdump <hexaddr> <hexlen> <file>: physical memory to a file, one mapped page at a time (read-only) */
static int do_memdump(ulong addr, ulong len, const char *path)
{
    long mem = sys4(NR_open, (long)"/dev/mem", 0x101000 /* O_RDONLY|O_SYNC */, 0, 0);
    long out = sys4(NR_open, (long)path, 0x241 /* O_WRONLY|O_CREAT|O_TRUNC */, 0644, 0);
    ulong off;

    if (mem < 0 || out < 0) {
        say("open failed\n");
        return 1;
    }
    for (off = 0; off < len; off += PAGE) {
        long m = sys6(NR_mmap2, 0, (long)PAGE, 1, 1, mem, (long)((addr + off) >> 12));
        if (m < 0 && m > -4096) {
            say("mmap failed at ");
            say_hex(addr + off);
            say("\n");
            return 1;
        }
        sys4(NR_write, out, m, (long)PAGE, 0);
        sys4(NR_munmap, m, (long)PAGE, 0, 0);
    }
    sys4(NR_close, out, 0, 0, 0);
    return 0;
}

static int do_coefdump(ulong page, ulong areg, ulong dreg, ulong d2reg, ulong count)
{
    long fd = sys4(NR_open, (long)"/dev/mem", 0x101002 /* O_RDWR|O_SYNC */, 0, 0);
    volatile unsigned short *a, *d, *d2;
    long m;
    ulong i;

    if (fd < 0) {
        say("open /dev/mem failed\n");
        return 1;
    }
    m = sys6(NR_mmap2, 0, (long)PAGE, 3, 1, fd, (long)(page >> 12));
    if (m < 0 && m > -4096) {
        say("mmap failed\n");
        return 1;
    }
    a = (volatile unsigned short *)(m + (long)areg);
    d = (volatile unsigned short *)(m + (long)dreg);
    d2 = (volatile unsigned short *)(m + (long)d2reg);
    for (i = 0; i < count && i < 512; i++) {
        *a = (unsigned short)i;
        say_hex(i);
        say(" = ");
        say_hex(*d);
        if (d2reg) {
            say(" ");
            say_hex(*d2);
        }
        say("\n");
    }
    return 0;
}

static volatile unsigned char *map_rw(ulong phys)
{
    long fd = sys4(NR_open, (long)"/dev/mem", 0x101002 /* O_RDWR|O_SYNC */, 0, 0);
    long m;

    if (fd < 0) {
        say("open /dev/mem failed\n");
        return 0;
    }
    m = sys6(NR_mmap2, 0, (long)PAGE, 3, 1, fd, (long)(phys >> 12));
    if (m < 0 && m > -4096) {
        say("mmap failed\n");
        return 0;
    }
    return (volatile unsigned char *)m;
}

/* poke <hexaddr> <hexvalue> (32-bit) / pokeh (16-bit): one register write, then a read back */
static int do_poke(ulong addr, ulong value, int half)
{
    volatile unsigned char *m = map_rw(addr & ~(PAGE - 1));

    if (!m) {
        return 1;
    }
    m += addr & (PAGE - 1);
    if (half) {
        *(volatile unsigned short *)m = (unsigned short)value;
        say_hex(*(volatile unsigned short *)m);
    } else {
        *(volatile unsigned int *)m = (unsigned int)value;
        say_hex(*(volatile unsigned int *)m);
    }
    say("\n");
    return 0;
}

/* audtone <hex seconds> <hex rate code>: the AUDVOC poly-ringer FIFO fed from the CPU with a
 * quarter-scale sine of 48 samples per period (1 kHz at 48 kHz, code 5; 919 Hz at 44.1 kHz, code 8).
 * POLYAUDMOD keeps its filter bits, DMA_EN is cleared and the rate set; it is restored at the end. */
static int do_audtone(ulong seconds, ulong rate)
{
    static const short quarter[13] = { 0, 1069, 2120, 3135, 4096, 4987, 5793, 6500, 7094, 7568, 7913, 8125, 8192 };
    volatile unsigned char *a = map_rw(0x30800000);
    volatile unsigned short *mod, *st;
    volatile unsigned int *fifo;
    unsigned short saved;
    ulong frames, sent = 0, under = 0, polls = 0;
    int phase = 0;

    if (!a) {
        return 1;
    }
    mod = (volatile unsigned short *)(a + 0xF60);
    st = (volatile unsigned short *)(a + 0xF64);
    fifo = (volatile unsigned int *)(a + 0x604);
    saved = *mod;
    *mod = (unsigned short)((saved & ~0xBC00u) | (rate << 10) | 1);    /* DMA_EN off, rate, PLYEN */
    frames = seconds * (rate == 8 ? 44100 : 48000);
    while (sent < frames && polls < 400000000ul) {
        unsigned short s = *st;
        unsigned int n = s & 0xFF;
        polls++;
        if (s & 0x200) {
            under++;
        }
        while (n-- && sent < frames) {
            int q = phase % 24, v = q <= 12 ? quarter[q] : quarter[24 - q];
            unsigned short x = (unsigned short)(phase < 24 ? v : -v);
            *fifo = ((unsigned int)x << 16) | x;
            phase = (phase + 1) % 48;
            sent++;
        }
    }
    *mod = saved;
    say("audtone: POLYAUDMOD was ");
    say_hex(saved);
    say(", frames ");
    say_hex(sent);
    say(", underflow polls ");
    say_hex(under);
    say("\n");
    return 0;
}

static long read_file(const char *path, unsigned char *buf, ulong max)
{
    long fd = sys4(NR_open, (long)path, 0, 0, 0);
    long n, total = 0;

    if (fd < 0) {
        say("open failed: ");
        say(path);
        say("\n");
        return -1;
    }
    while ((n = sys4(NR_read, fd, (long)(buf + total), (long)(max - (ulong)total),
                     0)) > 0) {
        total += n;
        if ((ulong)total == max) {
            say("file too large: ");
            say(path);
            say("\n");
            return -1;
        }
    }
    sys4(NR_close, fd, 0, 0, 0);
    return n < 0 ? -1 : total;
}

static ulong page_up(ulong v)
{
    return (v + PAGE - 1) & ~(PAGE - 1);
}

static int do_chain(const char *stub_path, const char *rom_path, const char *cfg_path)
{
    long stub_len, rom_len, r;
    unsigned char *rom;

    stub_len = read_file(stub_path, image, MAX_IMAGE);
    if (stub_len < 0x30 || *(unsigned int *)(image + 0x24) != 0x016F2818u ||
        *(unsigned int *)(image + 0x28) != LOAD_ADDR) {
        say("stub: not a boot_stub image\n");
        return 1;
    }
    rom = (unsigned char *)sys6(NR_mmap2, 0, (long)CHAIN_ROM_MAX,
                                3 /* PROT_READ|PROT_WRITE */,
                                0x22 /* MAP_PRIVATE|MAP_ANONYMOUS */, -1, 0);
    if ((long)rom < 0 && (long)rom > -4096) {
        say("mmap failed\n");
        return 1;
    }
    rom_len = read_file(rom_path, rom, CHAIN_ROM_MAX);
    if (rom_len <= 0) {
        return 1;
    }

    chain_desc[0] = CHAIN_MAGIC;
    chain_desc[1] = CHAIN_ROM_ADDR;
    chain_desc[2] = (unsigned int)rom_len;
    chain_desc[3] = 0;
    if (cfg_path) {
        long n = read_file(cfg_path, (unsigned char *)chain_desc + CHAIN_CONFIG_OFF, CHAIN_CONFIG_MAX - 1);
        if (n < 0) {
            return 1;
        }
        while (n > 0 && (((unsigned char *)chain_desc)[CHAIN_CONFIG_OFF + n - 1] == '\n' ||
                         ((unsigned char *)chain_desc)[CHAIN_CONFIG_OFF + n - 1] == '\r')) {
            n--;
        }
        ((unsigned char *)chain_desc)[CHAIN_CONFIG_OFF + n] = 0;
        chain_desc[3] = (unsigned int)n;
    }

    segs[0].buf = image;
    segs[0].bufsz = (size_t)stub_len;
    segs[0].mem = LOAD_ADDR;
    segs[0].memsz = (size_t)page_up((ulong)stub_len);
    segs[1].buf = chain_desc;
    segs[1].bufsz = PAGE;
    segs[1].mem = CHAIN_DESC_ADDR;
    segs[1].memsz = PAGE;
    segs[2].buf = rom;
    segs[2].bufsz = (size_t)rom_len;
    segs[2].mem = CHAIN_ROM_ADDR;
    segs[2].memsz = (size_t)page_up((ulong)rom_len);

    r = sys4(NR_kexec_load, (long)LOAD_ADDR, 3, (long)segs, 0);
    if (r != 0) {
        say("kexec_load failed: ");
        say_num(r);
        say("\n");
        return 1;
    }
    say("staged stub ");
    say_num(stub_len);
    say(" bytes + ROM ");
    say_num(rom_len);
    say(" bytes at 0x81800000\n");
    return 0;
}

static int do_log(void)
{
    long fd = sys4(NR_open, (long)"/dev/mem", 0x101000, 0, 0);
    volatile unsigned int *hdr;
    volatile unsigned char *data;
    long m1, m2;
    unsigned int idx, start, i;
    char c[1];

    if (fd < 0) {
        say("open /dev/mem failed\n");
        return 1;
    }
    m1 = sys6(NR_mmap2, 0, (long)PAGE, 1, 1, fd, (long)((LOG_HDR_ADDR & ~(PAGE - 1)) >> 12));
    m2 = sys6(NR_mmap2, 0, (long)LOG_SIZE, 1, 1, fd, (long)(LOG_DATA_ADDR >> 12));
    if ((m1 < 0 && m1 > -4096) || (m2 < 0 && m2 > -4096)) {
        say("mmap failed\n");
        return 1;
    }
    hdr = (volatile unsigned int *)(m1 + (long)(LOG_HDR_ADDR & (PAGE - 1)));
    data = (volatile unsigned char *)m2;
    if (hdr[0] != LOG_MAGIC) {
        say("no log (magic ");
        say_hex(hdr[0]);
        say(")\n");
        return 1;
    }
    idx = hdr[1];
    say("--- log: ");
    say_num((long)idx);
    say(" chars written ---\n");
    start = idx > LOG_SIZE ? idx - LOG_SIZE : 0;
    for (i = start; i < idx; i++) {
        c[0] = (char)data[i % LOG_SIZE];
        if (c[0] == '\r') {
            continue;
        }
        sys4(NR_write, 1, (long)c, 1, 0);
    }
    say("\n--- end ---\n");
    return 0;
}

/* biquadload <file> <hexcfg>: the 4 mixers' MPM biquad coefficients (240 little-endian 22-bit words, as
 * Linux chal_audiomixer_CfgIirCoeff: COEF_ADDR 0, then WDATAH = w >> 6, WDATAL = w & 0x3F, no reads),
 * BIQUAD_CFG = cfg | mixer << 14 for each mixer written first */
static void spin(int n)
{
    volatile int k;

    for (k = 0; k < n; k++) {
    }
}

static int do_biquadload(const char *path, ulong cfg)
{
    static unsigned int w[241];
    volatile unsigned char *a = map_rw(0x30800000);
    int i;

    if (!a || read_file(path, (unsigned char *)w, sizeof(w)) != 960) {
        say("need 960 bytes\n");
        return 1;
    }
    /* Linux order (AUDDRV_SetAudioMode): BIQUAD_CFG for the 4 mixers first, then each mixer's 60 words */
    for (i = 0; i < 4; i++) {
        *(volatile unsigned short *)(a + 0xFF6) = (unsigned short)(cfg | ((ulong)i << 14));
    }
    for (i = 0; i < 240; i++) {
        if (i % 60 == 0) {
            *(volatile unsigned short *)(a + 0xF9A) = (unsigned short)i;
        }
        *(volatile unsigned short *)(a + 0xF9C) = (unsigned short)(w[i] >> 6);
        spin(2000);
        *(volatile unsigned short *)(a + 0xF9E) = (unsigned short)(w[i] & 0x3F);
        spin(2000);
    }
    say("biquadload ok\n");
    return 0;
}

/* membench: read speed of a 1 MB buffer (beyond the 32 KB data cache) and of a 16 KB one (in it),
 * as the Symbian LCD driver's benchmark does, for comparison under Linux */
static unsigned int bench_buf[262144];
static unsigned long now_us(void)
{
    struct { long s, ns; } t;
    sys4(NR_clock_gettime, 1 /* CLOCK_MONOTONIC */, (long)&t, 0, 0);
    return (unsigned long)(t.s * 1000000 + t.ns / 1000);
}
static int do_membench(void)
{
    static const unsigned long sizes[2] = { 262144, 4096 };
    unsigned int sum = 0;
    int k;
    unsigned long i;
    for (i = 0; i < 262144; i++) {
        bench_buf[i] = (unsigned int)i;
    }
    {
        unsigned long t0 = now_us(), us;
        volatile unsigned int n;
        for (n = 0; n < 10000000; n++) {
        }
        us = now_us() - t0;
        say("10M volatile loop: ");
        say_num((long)us);
        say(" us\n");
    }
    for (k = 0; k < 2; k++) {
        unsigned long words = sizes[k], passes = 262144 / words * 4, p, t0, us;
        t0 = now_us();
        for (p = 0; p < passes; p++) {
            for (i = 0; i < words; i++) {
                sum += bench_buf[i];
            }
        }
        us = now_us() - t0;
        say(k == 0 ? "1 MB buffer: " : "16 KB buffer: ");
        say_num((long)(passes * words * 4 / (us ? us : 1)));
        say(" MB/s\n");
    }
    return sum == 1;
}

static int main_c(int argc, char **argv)
{
    if ((argc == 4 || argc == 5) && streq(argv[1], "chain")) {
        return do_chain(argv[2], argv[3], argc == 5 ? argv[4] : 0);
    }
    if (argc == 2 && streq(argv[1], "log")) {
        return do_log();
    }
    if (argc == 2 && streq(argv[1], "peek")) {
        return do_peek(CRUMB_ADDR, 0);
    }
    if (argc == 3 && streq(argv[1], "peek")) {
        return do_peek(parse_hex(argv[2]), 1);
    }
    if (argc == 3 && streq(argv[1], "peekb")) {
        return do_peek(parse_hex(argv[2]), 2);
    }
    if (argc == 3 && streq(argv[1], "peekh")) {
        return do_peek(parse_hex(argv[2]), 3);
    }
    if (argc == 4 && (streq(argv[1], "poke") || streq(argv[1], "pokeh"))) {
        return do_poke(parse_hex(argv[2]), parse_hex(argv[3]), argv[1][4] == 'h');
    }
    if (argc == 4 && streq(argv[1], "audtone")) {
        return do_audtone(parse_hex(argv[2]), parse_hex(argv[3]));
    }
    if (argc == 7 && streq(argv[1], "coefdump")) {
        return do_coefdump(parse_hex(argv[2]), parse_hex(argv[3]), parse_hex(argv[4]), parse_hex(argv[5]),
                           parse_hex(argv[6]));
    }
    if (argc == 5 && streq(argv[1], "i2cdump")) {
        return do_i2cdump(argv[2], parse_hex(argv[3]), parse_hex(argv[4]));
    }
    if (argc == 2 && streq(argv[1], "membench")) {
        return do_membench();
    }
    if (argc == 4 && streq(argv[1], "biquadload")) {
        return do_biquadload(argv[2], parse_hex(argv[3]));
    }
    if (argc == 5 && streq(argv[1], "memdump")) {
        return do_memdump(parse_hex(argv[2]), parse_hex(argv[3]), argv[4]);
    }
    if (argc == 4 && streq(argv[1], "alsatone")) {
        return do_alsatone(parse_hex(argv[2]), parse_hex(argv[3]));
    }
    if (argc == 6 && streq(argv[1], "i2cset")) {
        return do_i2cset(argv[2], parse_hex(argv[3]), parse_hex(argv[4]), parse_hex(argv[5]));
    }
    if (argc == 3 && streq(argv[1], "load")) {
        return do_load(argv[2]);
    }
    if (argc == 2 && streq(argv[1], "unload")) {
        return do_unload();
    }
    if (argc == 2 && streq(argv[1], "exec")) {
        return do_exec();
    }
    say("usage: kexec_stub load <file> | chain <stub> <rom> [config] | unload | exec |\n       peek [hexaddr] | peekb <hexaddr> | peekh <hexaddr> | i2cdump <bus> <hexaddr> <hexcount> |\n       i2cset <bus> <hexaddr> <hexreg> <hexval> | poke[h] <hexaddr> <hexval> | audtone <s> <rate> | log\n");
    return 2;
}

void __attribute__((noreturn, used)) c_start(long *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);

    sys4(NR_exit, main_c(argc, argv), 0, 0, 0);
    for (;;) {
    }
}

__asm__(
    ".text\n"
    ".global _start\n"
    "_start:\n"
    "    mov r0, sp\n"
    "    bl  c_start\n");
