/*
 * SDIO3 (microSD) on the BCM21553: a polled, PIO, READ-ONLY SD driver for
 * bring-up step 6, plus MBR / FAT32 boot-sector parsing.
 *
 * The controller is a standard SDHCI 2.0 core (Arasan, version 0x8101).
 * Register map: drivers/mmc/host/bcmsdhc.h. Clocks: CLKPWR + 0x1CC
 * (SDIO3 enable), SYSCFG + 0x154 (AHB). Linux gates both between requests,
 * so they read 0 under CWM when the card is idle.
 *
 * Only read commands are ever issued (CMD17). There is deliberately no
 * write path: the card holds the user's data.
 *
 * Original code (MIT). Mirrors s5360/sd.py.
 */

#include "bcm21553.h"

#define SDIO3_BASE              BCM21553_SDIO3_BASE
#define CLKPWR_SDIO3_ENABLE     0x081401CCu
#define SYSCFG_SDIO3_AHB_CLK_EN 0x08880154u

/* SDHCI registers */
#define SDHC_BLOCKSIZE      0x04u   /* 16-bit */
#define SDHC_BLOCKCOUNT     0x06u   /* 16-bit */
#define SDHC_ARGUMENT       0x08u
#define SDHC_TRANSFERMODE   0x0Cu   /* 16-bit */
#define SDHC_COMMAND        0x0Eu   /* 16-bit; writing it starts the command */
#define SDHC_RESP0          0x10u
#define SDHC_BUFFER         0x20u
#define SDHC_PRESENT_STATE  0x24u
#define SDHC_HOST_CONTROL   0x28u   /* 8-bit */
#define SDHC_POWER_CONTROL  0x29u   /* 8-bit */
#define SDHC_CLOCK_CONTROL  0x2Cu   /* 16-bit */
#define SDHC_TIMEOUT        0x2Eu   /* 8-bit */
#define SDHC_SOFT_RESET     0x2Fu   /* 8-bit */
#define SDHC_INT_STATUS     0x30u   /* normal (15:0) + error (31:16) */
#define SDHC_INT_ENABLE     0x34u
#define SDHC_INT_SIGNAL     0x38u
#define SDHC_CAPABILITIES   0x40u

#define STATE_CMD_INHIBIT   (1u << 0)
#define STATE_DAT_INHIBIT   (1u << 1)
#define STATE_CARD_INSERTED (1u << 16)

#define INT_CMD_COMPLETE    (1u << 0)
#define INT_XFER_COMPLETE   (1u << 1)
#define INT_BUF_READ_READY  (1u << 5)
#define INT_ERROR           (1u << 15)
#define INT_ERR_MASK        0xFFFF0000u

#define RESET_CMD           (1u << 1)
#define RESET_DAT           (1u << 2)

#define CLK_INT_EN          (1u << 0)
#define CLK_INT_STABLE      (1u << 1)
#define CLK_SD_EN           (1u << 2)

#define HOST_4BIT           (1u << 1)
#define HOST_HIGH_SPEED     (1u << 2)
#define POWER_ON_33V        0x0Fu   /* 3.3 V | bus power, as Linux left it */

/* Command register flags */
#define RSP_NONE   0x00u
#define RSP_136    0x01u
#define RSP_48     0x02u
#define RSP_48B    0x03u
#define CMD_CRC    (1u << 3)
#define CMD_IDX    (1u << 4)
#define CMD_DATA   (1u << 5)

#define R1   (RSP_48 | CMD_CRC | CMD_IDX)
#define R1B  (RSP_48B | CMD_CRC | CMD_IDX)
#define R2   (RSP_136 | CMD_CRC)
#define R3   (RSP_48)
#define R6   (RSP_48 | CMD_CRC | CMD_IDX)
#define R7   (RSP_48 | CMD_CRC | CMD_IDX)

#define XFER_BLKCNT_EN   (1u << 1)
#define XFER_AUTO_CMD12  (1u << 2)
#define XFER_READ        (1u << 4)
#define XFER_MULTI       (1u << 5)

#define SD_MULTI_MAX     128u       /* max blocks (64 KiB) per CMD18 burst */
#define SD_SPIN_MAX      2000000u

struct sd_card bcm_sd;

static volatile uint32_t *r32(uint32_t off)
{
    return (volatile uint32_t *)(SDIO3_BASE + off);
}

static volatile uint16_t *r16(uint32_t off)
{
    return (volatile uint16_t *)(SDIO3_BASE + off);
}

static volatile uint8_t *r8(uint32_t off)
{
    return (volatile uint8_t *)(SDIO3_BASE + off);
}

uint16_t bcm_sd_cmd_reg(unsigned index, unsigned flags)
{
    return (uint16_t)(((index & 0x3Fu) << 8) | (flags & 0xFFu));
}

/* SDHCI 2.0: SDCLK = base / (2 * field), field a power of two; 0 = base. */
uint32_t bcm_sd_clock_field(uint32_t base_hz, uint32_t target_hz)
{
    uint32_t div;

    if (target_hz >= base_hz) {
        return 0u;
    }
    for (div = 1u; div < 256u; div <<= 1) {
        if (base_hz / (2u * div) <= target_hz) {
            return div;
        }
    }
    return 128u;
}

static void sd_delay_ms(uint32_t ms)
{
    uint32_t start = bcm_irq_ticks, polls = 0;

    while (bcm_irq_ticks - start < ms && polls < 0xF0000000u) {
        polls++;
    }
}

static int sd_fail(uint32_t step, uint32_t status)
{
    bcm_sd.err = (step << 24) | (status >> 16);
    *r32(SDHC_INT_STATUS) = 0xFFFFFFFFu;
    *r8(SDHC_SOFT_RESET) = (uint8_t)(RESET_CMD | RESET_DAT);
    return -1;
}

static int sd_wait_int(uint32_t mask, uint32_t step)
{
    uint32_t spins = 0, st;

    for (;;) {
        st = *r32(SDHC_INT_STATUS);
        if (st & (INT_ERROR | INT_ERR_MASK)) {
            return sd_fail(step, st);
        }
        if (st & mask) {
            *r32(SDHC_INT_STATUS) = st & mask;   /* W1C */
            return 0;
        }
        if (++spins >= SD_SPIN_MAX) {
            return sd_fail(step, 0xEEEE0000u);
        }
    }
}

static int sd_cmd(unsigned index, uint32_t arg, unsigned flags, uint32_t step)
{
    uint32_t spins = 0;
    uint32_t inhibit = STATE_CMD_INHIBIT |
                       ((flags & CMD_DATA) ? STATE_DAT_INHIBIT : 0u);

    while (*r32(SDHC_PRESENT_STATE) & inhibit) {
        if (++spins >= SD_SPIN_MAX) {
            return sd_fail(step, 0xDDDD0000u);
        }
    }
    *r32(SDHC_INT_STATUS) = 0xFFFFFFFFu;
    *r32(SDHC_ARGUMENT) = arg;
    *r16(SDHC_COMMAND) = bcm_sd_cmd_reg(index, flags);
    return sd_wait_int(INT_CMD_COMPLETE, step);
}

static int sd_acmd(unsigned index, uint32_t arg, unsigned flags, uint32_t step)
{
    if (sd_cmd(55, (uint32_t)bcm_sd.rca << 16, R1, step)) {
        return -1;
    }
    return sd_cmd(index, arg, flags, step);
}

static void sd_set_clock(uint32_t field)
{
    uint32_t spins = 0;

    *r16(SDHC_CLOCK_CONTROL) = 0u;
    *r16(SDHC_CLOCK_CONTROL) = (uint16_t)((field << 8) | CLK_INT_EN);
    while (!(*r16(SDHC_CLOCK_CONTROL) & CLK_INT_STABLE)) {
        if (++spins >= SD_SPIN_MAX) {
            bcm_sd.err = 0x01000000u;
            break;
        }
    }
    *r16(SDHC_CLOCK_CONTROL) |= CLK_SD_EN;
}

int bcm_sd_read_block(uint32_t lba, uint32_t *buf)
{
    uint32_t arg = bcm_sd.high_capacity ? lba : lba * 512u;
    unsigned i;

    *r16(SDHC_BLOCKSIZE) = 512u;
    *r16(SDHC_BLOCKCOUNT) = 1u;
    *r16(SDHC_TRANSFERMODE) = (uint16_t)(XFER_READ | XFER_BLKCNT_EN);
    if (sd_cmd(17, arg, R1 | CMD_DATA, 0x20u)) {
        return -1;
    }
    if (sd_wait_int(INT_BUF_READ_READY, 0x21u)) {
        return -1;
    }
    for (i = 0; i < 128u; i++) {
        buf[i] = *r32(SDHC_BUFFER);
    }
    if (sd_wait_int(INT_XFER_COMPLETE, 0x22u)) {
        return -1;
    }
    return 0;
}

int bcm_sd_read_blocks(uint32_t lba, uint32_t count, uint32_t *buf)
{
    uint32_t arg = bcm_sd.high_capacity ? lba : lba * 512u;
    uint32_t b;
    unsigned i;

    if (count == 0u) {
        return 0;
    }
    if (count == 1u) {
        return bcm_sd_read_block(lba, buf);
    }
    *r16(SDHC_BLOCKSIZE) = 512u;
    *r16(SDHC_BLOCKCOUNT) = (uint16_t)count;
    *r16(SDHC_TRANSFERMODE) =
        (uint16_t)(XFER_MULTI | XFER_READ | XFER_AUTO_CMD12 | XFER_BLKCNT_EN);
    if (sd_cmd(18, arg, R1 | CMD_DATA, 0x24u)) {
        return -1;
    }
    for (b = 0; b < count; b++) {
        if (sd_wait_int(INT_BUF_READ_READY, 0x25u)) {
            return -1;
        }
        for (i = 0; i < 128u; i++) {
            *buf++ = *r32(SDHC_BUFFER);
        }
    }
    if (sd_wait_int(INT_XFER_COMPLETE, 0x26u)) {
        return -1;
    }
    return 0;
}

/* CMD6 mode 1, function group 1 = 1 (high speed); returns 0 if switched. */
static int sd_switch_high_speed(void)
{
    uint32_t st[16];
    unsigned i;

    *r16(SDHC_BLOCKSIZE) = 64u;
    *r16(SDHC_BLOCKCOUNT) = 1u;
    *r16(SDHC_TRANSFERMODE) = (uint16_t)(XFER_READ | XFER_BLKCNT_EN);
    if (sd_cmd(6, 0x80FFFFF1u, R1 | CMD_DATA, 0x1Bu)) {
        return -1;
    }
    if (sd_wait_int(INT_BUF_READ_READY, 0x1Cu)) {
        return -1;
    }
    for (i = 0; i < 16u; i++) {
        st[i] = *r32(SDHC_BUFFER);
    }
    if (sd_wait_int(INT_XFER_COMPLETE, 0x1Du)) {
        return -1;
    }
    return ((st[4] & 0xFu) == 1u) ? 0 : -1;
}

int bcm_sd_init(void)
{
    uint32_t caps, base_hz, ocr = 0, tries;

    bcm_sd.err = 0;
    bcm_sd.rca = 0;

    /* Cold-boot support: SDIO3 pinmux/pulls/drive and PMU DLDO1 (sd_a_vdd). */
    bcm_sd_pinmux();
    (void)bcm_pmu_enable_sd();

    /* Clocks to the controller (Linux leaves them gated when idle). */
    *(volatile uint32_t *)SYSCFG_SDIO3_AHB_CLK_EN = 1u;
    *(volatile uint32_t *)CLKPWR_SDIO3_ENABLE = 1u;
    sd_delay_ms(2);

    bcm_sd.present_state = *r32(SDHC_PRESENT_STATE);
    if (!(bcm_sd.present_state & STATE_CARD_INSERTED)) {
        return sd_fail(0x02u, 0);
    }

    /*
     * Reset CMD and DAT lines only. A full reset would clear the power
     * control register; card power (PMU sd_a_vdd) is left as Linux had it.
     */
    *r8(SDHC_SOFT_RESET) = (uint8_t)(RESET_CMD | RESET_DAT);
    tries = 0;
    while (*r8(SDHC_SOFT_RESET) & (RESET_CMD | RESET_DAT)) {
        if (++tries >= SD_SPIN_MAX) {
            return sd_fail(0x03u, 0);
        }
    }
    *r8(SDHC_POWER_CONTROL) = (uint8_t)POWER_ON_33V;
    *r8(SDHC_HOST_CONTROL) = 0u;               /* 1-bit, normal speed, SDMA sel */
    *r8(SDHC_TIMEOUT) = 0x0Eu;
    *r32(SDHC_INT_SIGNAL) = 0u;                /* polled: no IRQ lines */
    *r32(SDHC_INT_ENABLE) = 0x01FF00FFu & ~0x00000008u;  /* status latch, no DMA int */
    *r32(SDHC_INT_STATUS) = 0xFFFFFFFFu;

    caps = *r32(SDHC_CAPABILITIES);
    bcm_sd.caps = caps;
    base_hz = ((caps >> 8) & 0x3Fu) * 1000000u;
    if (base_hz == 0u) {
        base_hz = 50000000u;
    }
    bcm_sd.base_hz = base_hz;

    sd_set_clock(bcm_sd_clock_field(base_hz, 400000u));   /* identification */
    sd_delay_ms(2);

    if (sd_cmd(0, 0, RSP_NONE, 0x10u)) {                     /* GO_IDLE */
        return -1;
    }
    sd_delay_ms(2);
    if (sd_cmd(8, 0x1AAu, R7, 0x11u)) {                      /* SEND_IF_COND */
        return -1;
    }
    if ((*r32(SDHC_RESP0) & 0xFFFu) != 0x1AAu) {
        return sd_fail(0x12u, *r32(SDHC_RESP0) << 16);
    }
    for (tries = 0; tries < 1000u; tries++) {                /* up to ~1 s */
        if (sd_acmd(41, 0x40FF8000u, R3, 0x13u)) {           /* HCS + 2.7-3.6 V */
            return -1;
        }
        ocr = *r32(SDHC_RESP0);
        if (ocr & 0x80000000u) {
            break;
        }
        sd_delay_ms(1);
        if ((tries & 255u) == 0u) {
            bcm_wdt_kick();
        }
    }
    bcm_sd.ocr = ocr;
    if (!(ocr & 0x80000000u)) {
        return sd_fail(0x14u, 0);
    }
    bcm_sd.high_capacity = (ocr >> 30) & 1u;

    if (sd_cmd(2, 0, R2, 0x15u)) {                           /* ALL_SEND_CID */
        return -1;
    }
    bcm_sd.cid[0] = *r32(SDHC_RESP0 + 0x0u);
    bcm_sd.cid[1] = *r32(SDHC_RESP0 + 0x4u);
    bcm_sd.cid[2] = *r32(SDHC_RESP0 + 0x8u);
    bcm_sd.cid[3] = *r32(SDHC_RESP0 + 0xCu);
    if (sd_cmd(3, 0, R6, 0x16u)) {                           /* SEND_RELATIVE_ADDR */
        return -1;
    }
    bcm_sd.rca = (uint16_t)(*r32(SDHC_RESP0) >> 16);
    if (sd_cmd(9, (uint32_t)bcm_sd.rca << 16, R2, 0x17u)) {  /* SEND_CSD */
        return -1;
    }
    bcm_sd.csd[0] = *r32(SDHC_RESP0 + 0x0u);
    bcm_sd.csd[1] = *r32(SDHC_RESP0 + 0x4u);
    bcm_sd.csd[2] = *r32(SDHC_RESP0 + 0x8u);
    bcm_sd.csd[3] = *r32(SDHC_RESP0 + 0xCu);
    bcm_sd.sectors = bcm_sd_csd_sectors(bcm_sd.csd);

    if (sd_cmd(7, (uint32_t)bcm_sd.rca << 16, R1B, 0x18u)) { /* SELECT */
        return -1;
    }
    tries = 0;                                               /* R1b busy */
    while (*r32(SDHC_PRESENT_STATE) & STATE_DAT_INHIBIT) {
        if (++tries >= SD_SPIN_MAX) {
            return sd_fail(0x19u, 0);
        }
    }
    *r32(SDHC_INT_STATUS) = 0xFFFFFFFFu;
    if (sd_acmd(6, 2u, R1, 0x1Au)) {                         /* 4-bit bus */
        return -1;
    }
    *r8(SDHC_HOST_CONTROL) = (uint8_t)HOST_4BIT;
    {
        uint32_t def_field = bcm_sd_clock_field(base_hz, 25000000u);
        sd_set_clock(def_field);
        bcm_sd.clock_field = def_field;
        bcm_sd.high_speed = 0u;
        /* High-speed mode (up to 50 MHz -> 26 MHz from 52 MHz base), kept only
         * if sector 0 reads back with its 0xAA55 signature (as totoro_medsd). */
        if (sd_switch_high_speed() == 0) {
            uint32_t hs_field = bcm_sd_clock_field(base_hz, 50000000u);
            uint32_t mbr[128];
            *r8(SDHC_HOST_CONTROL) = (uint8_t)(HOST_4BIT | HOST_HIGH_SPEED);
            sd_set_clock(hs_field);
            if (bcm_sd_read_block(0u, mbr) == 0 && (mbr[127] >> 16) == 0xAA55u) {
                bcm_sd.clock_field = hs_field;
                bcm_sd.high_speed = 1u;
            } else {
                bcm_sd.err = 0u;
                *r8(SDHC_HOST_CONTROL) = (uint8_t)HOST_4BIT;
                sd_set_clock(def_field);
            }
        } else {
            bcm_sd.err = 0u;
        }
    }
    return 0;
}

/*
 * CSD v2 (SDHC/SDXC): C_SIZE is bits [69:48]; capacity = (C_SIZE+1) * 512 KiB.
 * SDHCI R2 responses drop the CRC byte, so the 120-bit value sits in
 * resp[0..3] with bit 0 of resp[0] = CSD bit 8.
 */
uint32_t bcm_sd_csd_sectors(const uint32_t resp[4])
{
    uint32_t structure = (resp[3] >> 22) & 0x3u;          /* CSD bits 127:126 */
    uint32_t c_size;

    if (structure == 1u) {
        /* CSD bits 69:48 -> response bits 61:40 */
        c_size = ((resp[1] >> 8) & 0x3FFFFFu);
        return (c_size + 1u) * 1024u;
    }
    {
        /* CSD v1: C_SIZE bits 73:62, C_SIZE_MULT 49:47, READ_BL_LEN 83:80 */
        uint32_t read_bl_len = (resp[2] >> 8) & 0xFu;
        uint32_t c_size1 = ((resp[2] & 0x3u) << 10) | (resp[1] >> 22);
        uint32_t mult = (resp[1] >> 7) & 0x7u;
        uint32_t blocks = (c_size1 + 1u) << (mult + 2u);
        return blocks << (read_bl_len > 9u ? read_bl_len - 9u : 0u);
    }
}

/* ---- MBR / FAT ----------------------------------------------------- */

static uint32_t le16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | (le16(p + 2) << 16);
}

int bcm_mbr_first_partition(const uint8_t *s, uint32_t *type, uint32_t *lba)
{
    unsigned i;

    if (s[510] != 0x55u || s[511] != 0xAAu) {
        return -1;
    }
    for (i = 0; i < 4u; i++) {
        const uint8_t *e = s + 446u + 16u * i;
        if (e[4] != 0u && le32(e + 8) != 0u) {
            *type = e[4];
            *lba = le32(e + 8);
            return (int)i;
        }
    }
    return -2;
}

int bcm_fat_parse_bpb(const uint8_t *s, struct fat_info *f)
{
    if (s[510] != 0x55u || s[511] != 0xAAu) {
        return -1;
    }
    f->bytes_per_sector = le16(s + 11);
    f->sectors_per_cluster = s[13];
    f->reserved = le16(s + 14);
    f->fats = s[16];
    f->root_entries = le16(s + 17);
    f->sectors_per_fat = le16(s + 22) ? le16(s + 22) : le32(s + 36);
    f->root_cluster = le32(s + 44);
    f->is_fat32 = (le16(s + 22) == 0u);
    f->fs_type_hi = le32(s + (f->is_fat32 ? 82 : 54));
    f->fs_type_lo = le32(s + (f->is_fat32 ? 86 : 58));
    if (f->bytes_per_sector != 512u || f->sectors_per_cluster == 0u ||
        f->fats == 0u) {
        return -2;
    }
    return 0;
}

uint32_t bcm_fat_root_lba(uint32_t part_lba, const struct fat_info *f)
{
    uint32_t first_data = part_lba + f->reserved + f->fats * f->sectors_per_fat;

    if (f->is_fat32) {
        return first_data + (f->root_cluster - 2u) * f->sectors_per_cluster;
    }
    return first_data;   /* FAT12/16: fixed root directory */
}

/* Count live 8.3 entries in one directory sector; copy the first name. */
uint32_t bcm_fat_dir_scan(const uint8_t *s, uint8_t first_name[11])
{
    uint32_t n = 0;
    unsigned i, k;
    int have = 0;

    for (i = 0; i < 16u; i++) {
        const uint8_t *e = s + 32u * i;
        if (e[0] == 0x00u) {
            break;                       /* end of directory */
        }
        if (e[0] == 0xE5u || e[11] == 0x0Fu || (e[11] & 0x08u)) {
            continue;                    /* deleted, LFN, volume label */
        }
        n++;
        if (!have) {
            for (k = 0; k < 11u; k++) {
                first_name[k] = e[k];
            }
            have = 1;
        }
    }
    return n;
}

static uint32_t fat_cache_buf[128] __attribute__((aligned(32)));
static uint32_t fat_bounce[128] __attribute__((aligned(32)));

static uint32_t fat32_cluster_lba(uint32_t part_lba, const struct fat_info *f,
                                  uint32_t cluster)
{
    uint32_t first_data = part_lba + f->reserved + f->fats * f->sectors_per_fat;
    return first_data + (cluster - 2u) * f->sectors_per_cluster;
}

/* Follow one FAT32 cluster link with a 1-sector cache. Returns 0 on I/O error. */
static uint32_t fat32_next_cluster(uint32_t part_lba, const struct fat_info *f,
                                   uint32_t cluster, uint32_t *cached_lba)
{
    uint32_t fat_lba = part_lba + f->reserved + (cluster >> 7);

    if (cluster < 2u) {
        return 0u;
    }
    if (fat_lba != *cached_lba) {
        if (bcm_sd_read_block(fat_lba, fat_cache_buf)) {
            return 0u;
        }
        *cached_lba = fat_lba;
    }
    return fat_cache_buf[cluster & 127u] & 0x0FFFFFFFu;
}

/*
 * Find a regular file by uppercase 8.3 name in a FAT32 root directory.
 * Returns 0 on match, -1 if not found, -2 on I/O or format error.
 */
int bcm_fat_find_root_file(uint32_t part_lba, const struct fat_info *f,
                           const uint8_t name11[11], uint32_t *first_cluster,
                           uint32_t *file_size)
{
    uint32_t cl = f->root_cluster;
    uint32_t cached_fat = 0xFFFFFFFFu;
    uint32_t hops, sec;
    unsigned i, k;

    if (!f->is_fat32 || cl < 2u) {
        return -2;
    }
    for (hops = 0; hops < 256u && cl >= 2u && cl < 0x0FFFFFF8u; hops++) {
        uint32_t base = fat32_cluster_lba(part_lba, f, cl);
        for (sec = 0; sec < f->sectors_per_cluster; sec++) {
            const uint8_t *s = (const uint8_t *)fat_bounce;
            if (bcm_sd_read_block(base + sec, fat_bounce)) {
                return -2;
            }
            for (i = 0; i < 16u; i++) {
                const uint8_t *e = s + 32u * i;
                int match = 1;
                if (e[0] == 0x00u) {
                    return -1;
                }
                if (e[0] == 0xE5u || e[11] == 0x0Fu || (e[11] & 0x18u)) {
                    continue;   /* deleted, LFN, volume label, subdirectory */
                }
                for (k = 0; k < 11u; k++) {
                    if (e[k] != name11[k]) {
                        match = 0;
                        break;
                    }
                }
                if (match) {
                    *first_cluster = (le16(e + 20) << 16) | le16(e + 26);
                    *file_size = le32(e + 28);
                    return 0;
                }
            }
        }
        cl = fat32_next_cluster(part_lba, f, cl, &cached_fat);
        if (cl == 0u) {
            return -2;
        }
    }
    return -1;
}

/*
 * Stream a FAT32 file into dst[0..file_size), coalescing contiguous clusters
 * into multi-block CMD18 bursts. Returns 0 on success, negative on error.
 */
int bcm_fat_read_file(uint32_t part_lba, const struct fat_info *f,
                      uint32_t first_cluster, uint32_t file_size,
                      uint8_t *dst, uint32_t max_bytes,
                      void (*progress)(uint32_t done, uint32_t total))
{
    uint32_t cached_fat = 0xFFFFFFFFu;
    uint32_t cl = first_cluster;
    uint32_t done = 0u, remaining = file_size;

    if (!f->is_fat32 || file_size > max_bytes) {
        return -1;
    }
    while (remaining > 0u) {
        uint32_t run_start = cl;
        uint32_t run_end = cl;
        uint32_t run_clusters = 1u;
        uint32_t next_cl;
        uint32_t start_lba, run_sectors, need_sectors;

        if (cl < 2u || cl >= 0x0FFFFFF8u) {
            return -2;      /* unexpected end of cluster chain */
        }
        need_sectors = (remaining + 511u) / 512u;
        next_cl = 0x0FFFFFFFu;
        while (run_clusters * f->sectors_per_cluster < need_sectors) {
            next_cl = fat32_next_cluster(part_lba, f, run_end, &cached_fat);
            if (next_cl == 0u) {
                return -3;  /* FAT read error */
            }
            if (next_cl != run_end + 1u ||
                run_clusters * f->sectors_per_cluster >= 512u) {
                break;
            }
            run_end = next_cl;
            run_clusters++;
        }

        start_lba = fat32_cluster_lba(part_lba, f, run_start);
        run_sectors = run_clusters * f->sectors_per_cluster;
        if (run_sectors > need_sectors) {
            run_sectors = need_sectors;
        }

        while (run_sectors > 0u && remaining > 0u) {
            if (remaining >= 512u && (((uintptr_t)(dst + done)) & 3u) == 0u) {
                uint32_t n = remaining / 512u;
                if (n > run_sectors) {
                    n = run_sectors;
                }
                if (n > SD_MULTI_MAX) {
                    n = SD_MULTI_MAX;
                }
                if (bcm_sd_read_blocks(start_lba, n, (uint32_t *)(dst + done))) {
                    return -4;
                }
                done += n * 512u;
                remaining -= n * 512u;
                start_lba += n;
                run_sectors -= n;
            } else {
                uint32_t chunk = remaining < 512u ? remaining : 512u;
                uint32_t k;
                const uint8_t *b = (const uint8_t *)fat_bounce;
                if (bcm_sd_read_block(start_lba, fat_bounce)) {
                    return -4;
                }
                for (k = 0u; k < chunk; k++) {
                    dst[done + k] = b[k];
                }
                done += chunk;
                remaining -= chunk;
                start_lba++;
                run_sectors--;
            }
            if (progress) {
                progress(done, file_size);
            }
        }
        cl = next_cl;
    }
    return 0;
}
