/*
 * Boot stub: first native payload, entered like a Linux zImage.
 * Implements bring-up steps 1..5 of docs/native/assp.md, records each
 * stage in a scratch-RAM breadcrumb and on UART-A, then soft-resets into
 * recovery so the result can be read back over adb without a serial
 * cable:
 *
 *   1. UART-A power-up and "hello" (bounded waits)
 *   3. INTC: mask and clear everything, enable GPT1 only
 *   4. GPT channel 1 at ~1 kHz, verified by polling its ISR bit
 *   5. LCDC test bars (red / green / blue / white)
 *   2. MMU on (identity map, Strongly Ordered I/O, high vectors -> DRAM)
 *      and exception vectors with per-mode stacks; SVC round trip
 *   4b. IRQ-driven tick: GPT1 -> INTC -> IRQ vector, 1024 ticks
 *   6. Hold the bars ~5 s on the IRQ tick, then reboot into recovery
 *
 * Any undefined instruction or abort records type/lr/fsr/far in the
 * breadcrumb and soft-resets into recovery too (bcm_fatal_exception).
 *
 * Build with -DBOOTSTUB_NO_RESET to stay in a heartbeat loop instead.
 * Nothing here touches NAND/OneNAND, the PMU or the modem.
 */

#include "bcm21553.h"

#define GPT_CHECK_POLLS  20000000u  /* bound for the 1 s tick check */
#define HOLD_TICKS       5000u      /* ~5 s with the bars on screen */
#define WDT_TIMEOUT_S    10u        /* watchdog period, 1 Hz clock */
#define CHAIN_WDT_TIMEOUT_S 30u     /* EKA2 boot until the variant kicks it */

/* totoro_init() is supplied by the variant; weak so the ASSP links alone. */
void __attribute__((weak)) totoro_init(void)
{
}

static uint32_t read_cpsr(void)
{
    uint32_t v;
    __asm__ volatile("mrs %0, cpsr" : "=r"(v));
    return v;
}

static uint32_t read_sctlr(void)
{
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(v));
    return v;
}

static void stage(uint32_t s)
{
    bcm_crumb(CRUMB_STAGE, s);
    bcm_crumb(CRUMB_FLAGS, bcm_diag_flags);
    bcm_wdt_kick();
}

/* Busy-loop iterations while the IRQ tick advances by n: a speed gauge. */
static uint32_t loops_per_ticks(uint32_t n)
{
    uint32_t start = bcm_irq_ticks, polls = 0;

    while (bcm_irq_ticks - start < n && polls < 0xF0000000u) {
        polls++;
    }
    return polls;
}

static uint32_t sector[128] __attribute__((aligned(32)));
static uint8_t cfg_buf[BCM_CHAIN_CONFIG_MAX] __attribute__((aligned(32)));

/* Progress bar geometry on the 240x320 panel during SD ROM loading. */
#define BAR_X0  20u
#define BAR_Y0  150u
#define BAR_X1  219u
#define BAR_Y1  169u
#define BAR_IN_X0 (BAR_X0 + 2u)
#define BAR_IN_Y0 (BAR_Y0 + 2u)
#define BAR_IN_X1 (BAR_X1 - 2u)
#define BAR_IN_Y1 (BAR_Y1 - 2u)
#define BAR_IN_W  (BAR_IN_X1 - BAR_IN_X0 + 1u)

static uint32_t bar_filled;

static void bar_init(void)
{
    bar_filled = 0u;
    bcm_lcdc_fill_rect(0u, 0u, SCREEN_W - 1u, SCREEN_H - 1u, 0x00081018u);
    bcm_lcdc_fill_rect(BAR_X0, BAR_Y0, BAR_X1, BAR_Y1, 0x00B0C0D0u);
    bcm_lcdc_fill_rect(BAR_IN_X0, BAR_IN_Y0, BAR_IN_X1, BAR_IN_Y1, 0x00101820u);
}

static void bar_progress(uint32_t done, uint32_t total)
{
    uint32_t w;

    bcm_wdt_kick();
    if (total == 0u) {
        return;
    }
    /* Avoid 32-bit overflow: done <= 64 MiB, scale by >> 10 first. */
    w = ((done >> 10) * BAR_IN_W) / ((total >> 10) ? (total >> 10) : 1u);
    if (w > BAR_IN_W) {
        w = BAR_IN_W;
    }
    if (w > bar_filled) {
        bcm_lcdc_fill_rect(BAR_IN_X0 + bar_filled, BAR_IN_Y0,
                           BAR_IN_X0 + w - 1u, BAR_IN_Y1, 0x0000C890u);
        bar_filled = w;
    }
}

static void write_board_config(const uint8_t *src, uint32_t len)
{
    volatile uint8_t *dst = (volatile uint8_t *)BCM_BOARD_CONFIG_ADDR;
    uint32_t i;

    if (len >= BCM_CHAIN_CONFIG_MAX) {
        len = BCM_CHAIN_CONFIG_MAX - 1u;
    }
    while (len > 0u && (src[len - 1u] == '\n' || src[len - 1u] == '\r' ||
                        src[len - 1u] == ' ' || src[len - 1u] == 0u)) {
        len--;
    }
    for (i = 0u; i < BCM_CHAIN_CONFIG_MAX; i++) {
        dst[i] = i < len ? src[i] : 0u;
    }
    ((volatile uint32_t *)BCM_CRUMB_ADDR)[CRUMB_CHAIN_CFG_LEN] =
        len | ((uint32_t)dst[0] << 16);
}

#ifdef BOOTSTUB_DIAG
static uint32_t pack4(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
#endif

static void sd_failed(void)
{
    bcm_diag_flags |= DIAG_SD_FAIL;
    bcm_crumb(CRUMB_SD_ERR, bcm_sd.err ? bcm_sd.err : 0xFF000000u);
    bcm_crumb(CRUMB_FLAGS, bcm_diag_flags);
    bcm_uart_puts("sd FAIL ");
    bcm_uart_puthex(bcm_sd.err);
    bcm_uart_puts("\n");
}

#ifdef BOOTSTUB_DIAG
/*
 * Step 6 (first half): bring up the card and read, never write, the MBR,
 * the FAT boot sector and the first root-directory sector; time a 128 KiB
 * read. Results go to the breadcrumb.
 */
static void sd_probe(void)
{
    const uint8_t *b = (const uint8_t *)sector;
    struct fat_info fat;
    uint32_t type = 0, lba = 0, root, start, i;
    uint8_t name[12] = { 0 };
    int part;

    if (bcm_sd_init()) {
        bcm_crumb(CRUMB_SD_PRESENT, bcm_sd.present_state);
        sd_failed();
        return;
    }
    bcm_crumb(CRUMB_SD_OCR, bcm_sd.ocr);
    bcm_crumb(CRUMB_SD_RCA, bcm_sd.rca);
    bcm_crumb(CRUMB_SD_SECTORS, bcm_sd.sectors);
    bcm_crumb(CRUMB_SD_CAPS, bcm_sd.caps);
    bcm_crumb(CRUMB_SD_CID3, bcm_sd.cid[3]);
    bcm_crumb(CRUMB_SD_PRESENT, bcm_sd.present_state);
    bcm_uart_puts("sd init ok\n");
    stage(STAGE_SD_INIT);

    if (bcm_sd_read_block(0, sector)) {
        sd_failed();
        return;
    }
    part = bcm_mbr_first_partition(b, &type, &lba);
    bcm_crumb(CRUMB_SD_MBR, ((uint32_t)b[510] << 16) | ((uint32_t)b[511] << 24) |
                            (type << 8) | ((uint32_t)part & 0xFFu));
    bcm_crumb(CRUMB_SD_PART_LBA, lba);
    if (part < 0) {
        bcm_sd.err = 0x30000000u | ((uint32_t)-part);
        sd_failed();
        return;
    }
    stage(STAGE_SD_MBR);

    if (bcm_sd_read_block(lba, sector)) {
        sd_failed();
        return;
    }
    if (bcm_fat_parse_bpb(b, &fat)) {
        bcm_sd.err = 0x31000000u;
        sd_failed();
        return;
    }
    bcm_crumb(CRUMB_SD_FAT_GEOM, fat.sectors_per_cluster | (fat.fats << 8) |
                                 (fat.is_fat32 << 16));
    bcm_crumb(CRUMB_SD_FS_TYPE_HI, fat.fs_type_hi);
    bcm_crumb(CRUMB_SD_FS_TYPE_LO, fat.fs_type_lo);

    root = bcm_fat_root_lba(lba, &fat);
    if (bcm_sd_read_block(root, sector)) {
        sd_failed();
        return;
    }
    bcm_crumb(CRUMB_SD_ROOT_ENTRIES, bcm_fat_dir_scan(b, name));
    bcm_crumb(CRUMB_SD_NAME0, pack4(name));
    bcm_crumb(CRUMB_SD_NAME1, pack4(name + 4));
    bcm_crumb(CRUMB_SD_NAME2, pack4(name + 8));
    bcm_uart_puts("sd fat ok\n");
    stage(STAGE_SD_FAT);

    start = bcm_irq_ticks;
    for (i = 0; i < 256u; i++) {
        if (bcm_sd_read_block(lba + i, sector)) {
            sd_failed();
            return;
        }
        if ((i & 63u) == 0u) {
            bcm_wdt_kick();
        }
    }
    bcm_crumb(CRUMB_SD_READ_TICKS, bcm_irq_ticks - start);
    bcm_crumb(CRUMB_SD_ERR, 0);
    bcm_uart_puts("sd speed ok\n");
    stage(STAGE_SD_SPEED);
}
#endif

/*
 * Optional Bluetooth files for totoro_bt.cpp: BCM4330.HCD and BTADDR.TXT, staged at
 * BCM_BT_PATCH_ADDR (layout in bcm21553.h). Absent or unreadable files stage length 0.
 */
static void stage_bt_files(uint32_t lba, const struct fat_info *fat)
{
    static const uint8_t hcd_name[11] = {
        'B', 'C', 'M', '4', '3', '3', '0', ' ', 'H', 'C', 'D'
    };
    static const uint8_t addr_name[11] = {
        'B', 'T', 'A', 'D', 'D', 'R', ' ', ' ', 'T', 'X', 'T'
    };
    volatile uint32_t *hdr = (volatile uint32_t *)BCM_BT_PATCH_ADDR;
    uint8_t *data = (uint8_t *)(BCM_BT_PATCH_ADDR + BCM_BT_PATCH_DATA_OFF);
    uint8_t *addr = (uint8_t *)(BCM_BT_PATCH_ADDR + BCM_BT_PATCH_ADDR_OFF);
    uint32_t cl = 0u, size = 0u, sum = 0u, hcd_len = 0u, addr_len = 0u, i;

    hdr[0] = 0u;    /* invalid until both lengths are final */
    if (bcm_fat_find_root_file(lba, fat, hcd_name, &cl, &size) == 0 &&
        size > 0u && size <= BCM_BT_PATCH_DATA_MAX &&
        bcm_fat_read_file(lba, fat, cl, size, data, BCM_BT_PATCH_DATA_MAX,
                          (void (*)(uint32_t, uint32_t))0) == 0) {
        hcd_len = size;
        for (i = 0u; i < size; i++) {
            sum += data[i];
        }
    }
    if (bcm_fat_find_root_file(lba, fat, addr_name, &cl, &size) == 0 &&
        size > 0u && size <= BCM_BT_PATCH_ADDR_MAX &&
        bcm_fat_read_file(lba, fat, cl, size, addr, BCM_BT_PATCH_ADDR_MAX,
                          (void (*)(uint32_t, uint32_t))0) == 0) {
        addr_len = size;
    }
    hdr[1] = hcd_len;
    hdr[2] = sum;
    hdr[3] = addr_len;
    hdr[0] = BCM_BT_PATCH_MAGIC;
    bcm_uart_puts("sd boot: BCM4330.HCD ");
    bcm_uart_puthex(hcd_len);
    bcm_uart_puts(", BTADDR.TXT ");
    bcm_uart_puthex(addr_len);
    bcm_uart_puts("\n");
}

/*
 * Optional Wi-Fi files for totoro_wifi.cpp: BCM4330.BIN (firmware) and NVRAM.TXT, staged at
 * BCM_WIFI_STAGE_ADDR (layout in bcm21553.h). Absent or unreadable files stage length 0.
 */
static uint32_t stage_one(uint32_t lba, const struct fat_info *fat, const uint8_t name[11],
                          uint8_t *dst, uint32_t max, uint32_t *sum)
{
    uint32_t cl = 0u, size = 0u, i, s = 0u;

    if (bcm_fat_find_root_file(lba, fat, name, &cl, &size) != 0 || size == 0u || size > max ||
        bcm_fat_read_file(lba, fat, cl, size, dst, max, (void (*)(uint32_t, uint32_t))0) != 0) {
        *sum = 0u;
        return 0u;
    }
    for (i = 0u; i < size; i++) {
        s += dst[i];
    }
    *sum = s;
    return size;
}

static void stage_wifi_files(uint32_t lba, const struct fat_info *fat)
{
    static const uint8_t fw_name[11] = {
        'B', 'C', 'M', '4', '3', '3', '0', ' ', 'B', 'I', 'N'
    };
    static const uint8_t nv_name[11] = {
        'N', 'V', 'R', 'A', 'M', ' ', ' ', ' ', 'T', 'X', 'T'
    };
    static const uint8_t mac_name[11] = {
        'W', 'L', 'A', 'N', 'M', 'A', 'C', ' ', 'T', 'X', 'T'
    };
    volatile uint32_t *hdr = (volatile uint32_t *)BCM_WIFI_STAGE_ADDR;
    uint32_t fw_sum = 0u, nv_sum = 0u, mac_sum, fw_len, nv_len, mac_len;

    hdr[0] = 0u;    /* invalid until the lengths are final */
    hdr[6] = 0u;
    fw_len = stage_one(lba, fat, fw_name, (uint8_t *)(BCM_WIFI_STAGE_ADDR + BCM_WIFI_FW_OFF),
                       BCM_WIFI_FW_MAX, &fw_sum);
    nv_len = stage_one(lba, fat, nv_name, (uint8_t *)(BCM_WIFI_STAGE_ADDR + BCM_WIFI_NV_OFF),
                       BCM_WIFI_NV_MAX, &nv_sum);
    mac_len = stage_one(lba, fat, mac_name, (uint8_t *)(BCM_WIFI_STAGE_ADDR + BCM_WIFI_MAC_OFF),
                        BCM_WIFI_MAC_MAX, &mac_sum);
    hdr[1] = fw_len;
    hdr[2] = fw_sum;
    hdr[3] = nv_len;
    hdr[4] = nv_sum;
    hdr[5] = mac_len;
    hdr[6] = BCM_WIFI_MAC_MAGIC;
    hdr[0] = BCM_WIFI_STAGE_MAGIC;
    bcm_uart_puts("sd boot: BCM4330.BIN ");
    bcm_uart_puthex(fw_len);
    bcm_uart_puts(", NVRAM.TXT ");
    bcm_uart_puthex(nv_len);
    bcm_uart_puts(", WLANMAC.TXT ");
    bcm_uart_puthex(mac_len);
    bcm_uart_puts("\n");
}

/*
 * Cold-boot / self-load path: look for SYMBIAN.IMG (and optional SYMBIAN.CFG)
 * in the FAT32 root directory of partition 1, stream the ROM to 0x81800000
 * with multi-block CMD18, stage the board config at 0x28006000, and jump into
 * the EKA2 bootstrap. Returns only if no image was found or an error occurred.
 */
static void sd_boot_if_present(void)
{
    static const uint8_t img_name[11] = {
        'S', 'Y', 'M', 'B', 'I', 'A', 'N', ' ', 'I', 'M', 'G'
    };
    static const uint8_t cfg_name[11] = {
        'S', 'Y', 'M', 'B', 'I', 'A', 'N', ' ', 'C', 'F', 'G'
    };
    const uint8_t *b = (const uint8_t *)sector;
    struct fat_info fat;
    uint32_t type = 0u, lba = 0u;
    uint32_t img_cl = 0u, img_size = 0u;
    uint32_t cfg_cl = 0u, cfg_size = 0u;
    uint32_t t0, elapsed;
    int part, r;

    if (bcm_sd_init()) {
        bcm_crumb(CRUMB_SD_PRESENT, bcm_sd.present_state);
        sd_failed();
        return;
    }
    bcm_crumb(CRUMB_SD_OCR, bcm_sd.ocr);
    bcm_crumb(CRUMB_SD_RCA, bcm_sd.rca);
    bcm_crumb(CRUMB_SD_SECTORS, bcm_sd.sectors);
    bcm_crumb(CRUMB_SD_CAPS, bcm_sd.caps);
    bcm_crumb(CRUMB_SD_CID3, bcm_sd.cid[3]);
    bcm_crumb(CRUMB_SD_PRESENT, bcm_sd.present_state);
    stage(STAGE_SD_INIT);

    if (bcm_sd_read_block(0u, sector)) {
        sd_failed();
        return;
    }
    part = bcm_mbr_first_partition(b, &type, &lba);
    bcm_crumb(CRUMB_SD_MBR, ((uint32_t)b[510] << 16) | ((uint32_t)b[511] << 24) |
                            (type << 8) | ((uint32_t)part & 0xFFu));
    bcm_crumb(CRUMB_SD_PART_LBA, lba);
    if (part < 0) {
        bcm_sd.err = 0x30000000u | ((uint32_t)-part);
        sd_failed();
        return;
    }
    stage(STAGE_SD_MBR);

    if (bcm_sd_read_block(lba, sector)) {
        sd_failed();
        return;
    }
    if (bcm_fat_parse_bpb(b, &fat) || !fat.is_fat32) {
        bcm_sd.err = 0x31000000u;
        sd_failed();
        return;
    }
    bcm_crumb(CRUMB_SD_FAT_GEOM, fat.sectors_per_cluster | (fat.fats << 8) |
                                 (fat.is_fat32 << 16));
    bcm_crumb(CRUMB_SD_FS_TYPE_HI, fat.fs_type_hi);
    bcm_crumb(CRUMB_SD_FS_TYPE_LO, fat.fs_type_lo);
    stage(STAGE_SD_FAT);

    r = bcm_fat_find_root_file(lba, &fat, img_name, &img_cl, &img_size);
    if (r != 0) {
        bcm_uart_puts("sd boot: SYMBIAN.IMG not found\n");
        return;
    }
    if (img_size == 0u || img_size > BCM_CHAIN_ROM_MAX) {
        bcm_uart_puts("sd boot: bad SYMBIAN.IMG size ");
        bcm_uart_puthex(img_size);
        bcm_uart_puts("\n");
        bcm_sd.err = 0x32000000u;
        sd_failed();
        return;
    }

    bar_init();

    /* Optional SYMBIAN.CFG board config string. */
    if (bcm_fat_find_root_file(lba, &fat, cfg_name, &cfg_cl, &cfg_size) == 0 &&
        cfg_size > 0u) {
        uint32_t to_read = cfg_size < (BCM_CHAIN_CONFIG_MAX - 1u)
                               ? cfg_size
                               : (BCM_CHAIN_CONFIG_MAX - 1u);
        if (bcm_fat_read_file(lba, &fat, cfg_cl, to_read, cfg_buf,
                              BCM_CHAIN_CONFIG_MAX - 1u, (void (*)(uint32_t, uint32_t))0) == 0) {
            write_board_config(cfg_buf, to_read);
            bcm_uart_puts("sd boot: SYMBIAN.CFG ");
            bcm_uart_puthex(to_read);
            bcm_uart_puts(" bytes\n");
        } else {
            write_board_config(cfg_buf, 0u);
            bcm_uart_puts("sd boot: SYMBIAN.CFG read error\n");
        }
    } else {
        write_board_config(cfg_buf, 0u);
        bcm_uart_puts("sd boot: no SYMBIAN.CFG\n");
    }

    stage_bt_files(lba, &fat);
    stage_wifi_files(lba, &fat);

    bcm_uart_puts("sd boot: loading SYMBIAN.IMG ");
    bcm_uart_puthex(img_size);
    bcm_uart_puts(" bytes (hs=");
    bcm_uart_puthex(bcm_sd.high_speed);
    bcm_uart_puts(")\n");

    t0 = bcm_irq_ticks;
    r = bcm_fat_read_file(lba, &fat, img_cl, img_size,
                          (uint8_t *)BCM_CHAIN_ROM_ADDR, BCM_CHAIN_ROM_MAX,
                          bar_progress);
    elapsed = bcm_irq_ticks - t0;
    if (r != 0) {
        bcm_lcdc_fill_rect(BAR_IN_X0, BAR_IN_Y0, BAR_IN_X1, BAR_IN_Y1, 0x00E02020u);
        bcm_sd.err = bcm_sd.err ? bcm_sd.err : (0x33000000u | ((uint32_t)-r));
        sd_failed();
        return;
    }

    bcm_lcdc_fill_rect(BAR_IN_X0, BAR_IN_Y0, BAR_IN_X1, BAR_IN_Y1, 0x0020E060u);
    bcm_crumb(CRUMB_SD_READ_TICKS, elapsed);
    bcm_crumb(CRUMB_SD_ERR, 0u);
    bcm_crumb(CRUMB_CHAIN_ROM, BCM_CHAIN_ROM_ADDR);
    bcm_crumb(CRUMB_CHAIN_SIZE, img_size);
    bcm_uart_puts("sd boot: loaded in ");
    bcm_uart_puthex(elapsed);
    bcm_uart_puts(" ticks -> EKA2\n");

    bcm_irq_disable();
    bcm_intc_mask_all();
    bcm_crumb(CRUMB_WDT_CR, bcm_wdt_start(CHAIN_WDT_TIMEOUT_S));
    stage(STAGE_SD_BOOT);
    bcm_chain_jump(BCM_CHAIN_ROM_ADDR);
}

/*
 * EKA2 chain load: if kexec_stub "chain" left a descriptor, hand over to the
 * Symbian ROM's bootstrap. The watchdog stays armed (the totoro variant
 * kicks it from the nanokernel tick), the log ring stays open for the
 * bootstrap and kernel. The descriptor is consumed so a stale copy in RAM
 * can never redirect a later plain run.
 */
static void chain_if_requested(void)
{
    volatile uint32_t *d = (volatile uint32_t *)BCM_CHAIN_DESC_ADDR;
    uint32_t rom, size;

    if (d[0] != BCM_CHAIN_MAGIC) {
        return;
    }
    rom = d[1];
    size = d[2];
    d[0] = 0u;
    bcm_crumb(CRUMB_CHAIN_ROM, rom);
    bcm_crumb(CRUMB_CHAIN_SIZE, size);
    if (rom != BCM_CHAIN_ROM_ADDR || size == 0u || size > BCM_CHAIN_ROM_MAX) {
        bcm_uart_puts("chain: bad descriptor\n");
        return;
    }
    bcm_uart_puts("totoro chain -> EKA2 ROM at ");
    bcm_uart_puthex(rom);
    bcm_uart_puts(" size ");
    bcm_uart_puthex(size);
    bcm_uart_puts("\n");
    /* Board config for qembian's stand-ins (BoardConfig()): the "key=value;..."
     * string from the descriptor page, NUL-padded, into the scratch-RAM window. */
    {
        const volatile uint8_t *src = (const volatile uint8_t *)(BCM_CHAIN_DESC_ADDR + BCM_CHAIN_CONFIG_OFF);
        volatile uint8_t *dst = (volatile uint8_t *)BCM_BOARD_CONFIG_ADDR;
        uint32_t i, end = 0;
        for (i = 0; i < BCM_CHAIN_CONFIG_MAX; i++) {
            uint8_t c = end ? 0 : src[i];
            if (!c) end = 1;
            dst[i] = c;
        }
        ((volatile uint32_t *)BCM_CRUMB_ADDR)[CRUMB_CHAIN_CFG_LEN] = d[3] | ((uint32_t)dst[0] << 16);
        bcm_uart_puts("chain: board config ");
        bcm_uart_puthex(d[3]);
        bcm_uart_puts(" bytes\n");
    }
    bcm_intc_mask_all();                  /* Linux left sources enabled */
    bcm_crumb(CRUMB_WDT_CR, bcm_wdt_start(CHAIN_WDT_TIMEOUT_S));
    stage(STAGE_CHAIN);
    bcm_chain_jump(rom);
}

void bcm_boot_main(uint32_t machine, uint32_t atags)
{
#ifdef BOOTSTUB_DIAG
    uint32_t ticks;
#endif

    bcm_crumb_clear();
    /* Safety net first: any hang from here on resets into recovery and
     * keeps scratch RAM (and so this breadcrumb). Kicked at every stage
     * and every 1024 IRQ ticks. */
    bcm_crumb(CRUMB_WDT_CR, bcm_wdt_start(WDT_TIMEOUT_S));
    bcm_crumb(CRUMB_MACHINE, machine);
    bcm_crumb(CRUMB_ATAGS, atags);
    bcm_crumb(CRUMB_CPSR, read_cpsr());
    bcm_crumb(CRUMB_SCTLR, read_sctlr());
    bcm_crumb(CRUMB_UART_LSR, bcm_uart_lsr());
    bcm_crumb(CRUMB_LCDC_CR, bcm_lcdc_cr());
    bcm_crumb(CRUMB_LCDC_STATUS, bcm_lcdc_status());
    stage(STAGE_ENTRY);

    bcm_crumb(CRUMB_UART_DIV, bcm_uart_power_up());
    bcm_crumb(CRUMB_UART_UCR, *bcm_reg(BCM21553_UART_A_BASE, 0x100u));
    bcm_crumb(CRUMB_UART_LSR_UP, bcm_uart_lsr());

    bcm_log_init();
    chain_if_requested();

    bcm_uart_hello();
    bcm_uart_puts("machine ");
    bcm_uart_puthex(machine);
    bcm_uart_puts(" atags ");
    bcm_uart_puthex(atags);
    bcm_uart_puts("\n");
    stage(STAGE_UART);

    totoro_init();
    bcm_uart_puts("variant ok\n");
    stage(STAGE_VARIANT);

    /* Linux (under kexec) or the bootloader leaves sources enabled:
     * mask and clear everything, then enable only the tick. */
    bcm_intc_mask_all();
    bcm_intc_enable(IRQ_GPT1);
    stage(STAGE_INTC);

    bcm_gpt_start_1khz();
#ifdef BOOTSTUB_DIAG
    ticks = bcm_gpt_wait_ticks(1024u, GPT_CHECK_POLLS);
    bcm_crumb(CRUMB_TICKS, ticks);
    bcm_crumb(CRUMB_GPT_CSR,
              *bcm_reg(BCM21553_GPTIMER_BASE, GPT_CSR(GPT_TICK_CHANNEL)));
    if (ticks < 1024u) {
        bcm_diag_flags |= DIAG_GPT_TIMEOUT;
    }
    bcm_uart_puts(ticks >= 1024u ? "gpt ok\n" : "gpt TIMEOUT\n");
    stage(STAGE_GPT);

    bcm_lcdc_test_bars();
    bcm_crumb(CRUMB_LCDC_CR, bcm_lcdc_cr());
    bcm_crumb(CRUMB_LCDC_STATUS, bcm_lcdc_status());
    bcm_uart_puts((bcm_diag_flags & DIAG_LCDC_TIMEOUT) ? "lcdc TIMEOUT\n"
                                                       : "lcdc ok\n");
    stage(STAGE_LCDC);

    /* Step 2: MMU (identity map + high vectors), caches still off. */
    bcm_crumb(CRUMB_SCTLR_MMU, bcm_mmu_enable());
    bcm_uart_puts("mmu ok\n");
    stage(STAGE_MMU);

    bcm_vectors_install();
    bcm_uart_puts("vectors ok\n");
    stage(STAGE_VECTORS);

    /* Exception round trip through the new table. */
    ticks = bcm_svc_call(0x1234u, 0x1111u);
    bcm_crumb(CRUMB_SVC_RESULT, ticks);
    if (ticks != ((0x42u << 16) ^ 0x2345u)) {
        bcm_diag_flags |= DIAG_SVC_MISMATCH;
    }
    bcm_uart_puts("svc ok\n");
    stage(STAGE_SVC);

    /* Interrupt-driven tick: GPT1 -> INTC -> IRQ vector -> handler. */
    bcm_irq_ticks = 0;
    bcm_irq_enable();
    {
        uint32_t polls = 0;
        while (bcm_irq_ticks < 1024u && polls < GPT_CHECK_POLLS) {
            polls++;
        }
    }
    bcm_crumb(CRUMB_IRQ_TICKS, bcm_irq_ticks);
    bcm_crumb(CRUMB_IRQ_COUNT, bcm_irq_count);
    bcm_crumb(CRUMB_IRQ_SPURIOUS, bcm_irq_spurious);
    if (bcm_irq_ticks < 1024u) {
        bcm_diag_flags |= DIAG_IRQ_TICK_TIMEOUT;
    }
    bcm_uart_puts(bcm_irq_ticks >= 1024u ? "irq tick ok\n" : "irq tick TIMEOUT\n");
    stage(STAGE_IRQ_TICK);

    /* Caches: measure the same busy loop before and after. */
    bcm_crumb(CRUMB_LOOPS_UNCACHED, loops_per_ticks(256u));
    bcm_crumb(CRUMB_SCTLR_CACHE, bcm_caches_enable());
    bcm_crumb(CRUMB_LOOPS_CACHED, loops_per_ticks(256u));
    bcm_uart_puts("caches ok\n");
    stage(STAGE_CACHES);

    sd_probe();
#else
    /* Fast path: MMU + vectors + IRQ tick + caches on, then boot SYMBIAN.IMG
     * from SD FAT32 if present. Falls back to test bars + recovery reset. */
    bcm_crumb(CRUMB_GPT_CSR,
              *bcm_reg(BCM21553_GPTIMER_BASE, GPT_CSR(GPT_TICK_CHANNEL)));
    stage(STAGE_GPT);
    bcm_crumb(CRUMB_SCTLR_MMU, bcm_mmu_enable());
    stage(STAGE_MMU);
    bcm_vectors_install();
    stage(STAGE_VECTORS);
    bcm_irq_ticks = 0;
    bcm_irq_enable();
    bcm_crumb(CRUMB_SCTLR_CACHE, bcm_caches_enable());
    stage(STAGE_CACHES);

    sd_boot_if_present();

    /* No SYMBIAN.IMG or load failed: show bars unless error bar is already up. */
    if (!(bcm_diag_flags & DIAG_SD_FAIL)) {
        bcm_lcdc_test_bars();
    }
#endif

#ifdef BOOTSTUB_NO_RESET
    for (uint32_t t = 0;;) {
        if (bcm_irq_ticks - t >= 1024u) {
            t = bcm_irq_ticks;
            bcm_uart_putc('.');
        }
    }
#else
    (void)loops_per_ticks(HOLD_TICKS);
    bcm_crumb(CRUMB_IRQ_TICKS, bcm_irq_ticks);
    bcm_crumb(CRUMB_IRQ_COUNT, bcm_irq_count);
    bcm_crumb(CRUMB_IRQ_SPURIOUS, bcm_irq_spurious);
    stage(STAGE_HOLD_DONE);

#ifdef BOOTSTUB_WDT_TEST
    /*
     * Watchdog self-test (verified 2026-11-15): stop kicking and let it
     * bite; fall back to a soft reset after twice the timeout.
     */
    stage(STAGE_WDT_TEST);
    bcm_wdt_stop_kicking();
    bcm_uart_puts("wdt test: waiting for reset\n");
    (void)loops_per_ticks(2u * 1024u * WDT_TIMEOUT_S);
    bcm_diag_flags |= DIAG_WDT_NO_RESET;
    bcm_crumb(CRUMB_FLAGS, bcm_diag_flags);
#endif
    bcm_irq_disable();
    bcm_uart_puts("reset -> recovery\n");
    bcm_soft_reset(REBOOT_MODE_RECOVERY);
#endif
}
