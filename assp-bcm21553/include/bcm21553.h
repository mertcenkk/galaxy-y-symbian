#ifndef BCM21553_H
#define BCM21553_H

#include <stdint.h>

/* Physical bases: mach-bcm215xx/include/mach/hardware.h */
#define BCM21553_LCDC_BASE     0x08030000u
#define BCM21553_SDIO1_BASE    0x08110000u
#define BCM21553_SDIO3_BASE    0x08400000u
#define BCM21553_INTC_BASE     0x08810000u
#define BCM21553_UART_A_BASE   0x08820000u
#define BCM21553_GPTIMER_BASE  0x08830100u
#define BCM21553_I2S_BASE      0x088C0000u
#define BCM21553_GPIO_BASE     0x088CE000u
#define BCM21553_V3D_BASE      0x08950000u
#define BCM21553_SCRATCH_BASE  0x28000000u

/* DRAM visible to the AP: CONFIG_SDRAM_BASE_ADDR in totoro defconfigs. */
#define BCM21553_SDRAM_BASE    0x81600000u

/* LCDC AHB clock gate (plat-bcmap/csl/csl_lcdc.c CSL_LCDC_ENA_AHB_CLK). */
#define BCM21553_LCDC_AHB_CLK  0x0888012Cu

#define IRQ_UARTA     2
#define IRQ_KEYPAD    5
#define IRQ_GPT1      11
#define IRQ_SDIO1     27
#define IRQ_SDIO3     57
#define IRQ_LCD_TEAR  83
#define IRQ_AUDVOC    87
#define IRQ_IPC_A2C   94
#define IRQ_IPC_C2A   95

#define INTC_IMSR0    0x00Cu
#define INTC_IMSR1    0x10Cu
#define INTC_IMSR2    0x18Cu

/*
 * GPT block (plat-bcmap/gpt.c). One shared ISR word, then six channels
 * at a 0x10 stride. All channels share IRQ_GPT1.
 */
#define GPT_ISR                 0x00u
#define GPT_CSR(n)              (0x10u * (n) + 0x04u)
#define GPT_RELOAD(n)           (0x10u * (n) + 0x08u)
#define GPT_VALUE(n)            (0x10u * (n) + 0x0Cu)
#define GPT_CSR_EN              (1u << 31)
#define GPT_CSR_CLKSEL          (1u << 30)  /* 26 MHz */
#define GPT_CSR_INT_EN          (1u << 27)
#define GPT_CSR_CLKSEL1         (1u << 25)  /* 1 MHz */
#define GPT_CSR_TIMER_PWRON     (1u << 24)
#define GPT_CSR_INT_FLAG        (1u << 0)   /* write 1 to clear */
#define GPT_NUM                 6u
#define GPT_TICK_CHANNEL        1u          /* Linux clockevent uses index 1 */

#define SCREEN_W 240
#define SCREEN_H 320

#define GPIO_TSP_INT          30
#define GPIO_WL_REG_ON        24  /* WLAN only: BT has its own lines */
#define GPIO_BT_N_RESET       20
#define GPIO_BT_VREG          21
#define GPIO_SD_CD            16

/*
 * Breadcrumb in on-chip scratch RAM: survives a soft reset, readable from
 * Linux via /dev/mem (tools/kexec-stub "peek"). Linux uses scratch +0x0
 * (CRC code), +0x4000/+0x4010 (INFORM), +0x7000 (V3D sync). The bootloader
 * zeroes +0x8000..+0xFFFF on reset; +0x1000..+0x6FFF keeps power-on noise
 * across resets (checked on device), so +0x5000 is used.
 */
#define BCM_CRUMB_ADDR   0x28005000u
#define BCM_CRUMB_WORDS  48u
#define BCM_CRUMB_MAGIC  0xE4A20004u

/*
 * High vectors: VA 0xFFF00000 is mapped to this DRAM section, so the
 * vector page VA 0xFFFF0000 is PA 0x817F0000 (inside Linux's mem=362M,
 * well clear of the stub at 0x81608000).
 */
#define BCM_VECTOR_SECTION_PA  0x81700000u

/*
 * Chain load (EKA2 E1): kexec_stub "chain" puts a descriptor page here and
 * the Symbian ROM image at BCM_CHAIN_ROM_ADDR. Must match kexec_stub.c.
 */
#define BCM_CHAIN_DESC_ADDR    0x816FF000u
#define BCM_CHAIN_ROM_ADDR     0x81800000u
#define BCM_CHAIN_MAGIC        0x314E4843u   /* "CHN1" */
#define BCM_CHAIN_ROM_MAX      0x04000000u   /* 64 MB ROM slot (totoro.inc) */
#define BCM_CHAIN_CONFIG_OFF   0x100u        /* board config string in the descriptor page */
#define BCM_CHAIN_CONFIG_MAX   0x400u
/* Board config window for qembian stand-ins (BoardConfig(): KHwSVPPlatformDevice + 0x400) */
#define BCM_BOARD_CONFIG_ADDR  0x28006000u

/*
 * Bluetooth staging (sd boot): optional BCM4330.HCD (Broadcom patchram) and BTADDR.TXT
 * ("00:11:22:AA:BB:CC" form) from the card's root, for the variant's totoro_bt.cpp. Lives in the
 * vector section below the vector page (0x817F0000), which neither the stub nor EKA2 uses.
 * Header (words): magic, hcd bytes, hcd sum32, addr bytes, then addr text at +0x10 (32 max),
 * hcd data at +0x40. Rewritten on every sd boot, so a stale area is never trusted by magic alone.
 */
#define BCM_BT_PATCH_ADDR      0x81700000u
#define BCM_BT_PATCH_MAGIC     0x31505442u   /* "BTP1" */
#define BCM_BT_PATCH_ADDR_OFF  0x10u
#define BCM_BT_PATCH_ADDR_MAX  0x20u
#define BCM_BT_PATCH_DATA_OFF  0x40u
#define BCM_BT_PATCH_DATA_MAX  (0x00080000u - BCM_BT_PATCH_DATA_OFF)

/*
 * Wi-Fi staging (sd boot): optional BCM4330.BIN (firmware) and NVRAM.TXT from the card's root, for the
 * variant's totoro_wifi.cpp. 0x81780000..0x817EFFFF, after the Bluetooth area, below the vector page
 * (tests/test_wifi.py checks the fit).
 * Header (words): magic, fw bytes, fw sum32, nvram bytes, nvram sum32, MAC text bytes, MAC magic; fw at
 * +0x40, nvram at +0x6C000 (16 KB, ending exactly at the vector page 0x817F0000).
 * Optional WLANMAC.TXT (the phone's /data/misc/wifi/.nvmac.info, "02:00:00:00:00:5A" form) at +0x20, 32
 * bytes max; word 6 = BCM_WIFI_MAC_MAGIC marks words 5/6 as written (stubs before it left them alone).
 */
#define BCM_WIFI_STAGE_ADDR    0x81780000u
#define BCM_WIFI_STAGE_MAGIC   0x31504657u   /* "WFP1" */
#define BCM_WIFI_MAC_MAGIC     0x31434D57u   /* "WMC1" */
#define BCM_WIFI_MAC_OFF       0x20u
#define BCM_WIFI_MAC_MAX       0x20u
#define BCM_WIFI_FW_OFF        0x40u
#define BCM_WIFI_FW_MAX        (0x0006C000u - BCM_WIFI_FW_OFF)
#define BCM_WIFI_NV_OFF        0x0006C000u
#define BCM_WIFI_NV_MAX        0x00004000u

/*
 * Log ring in scratch RAM, shared with the totoro bootstrap (DoWriteC) and
 * variant (debug output). Header: { magic, chars written }. Data is
 * untouched by Linux and the bootloader (checked on device) and survives
 * watchdog/soft resets. Read with "kexec_stub log".
 */
#define BCM_LOG_HDR_ADDR       0x28005100u
#define BCM_LOG_DATA_ADDR      0x28001000u
#define BCM_LOG_SIZE           0x2000u
#define BCM_LOG_MAGIC          0x31474F4Cu   /* "LOG1" */
enum {
    CRUMB_MAGIC = 0,     /* BCM_CRUMB_MAGIC once the stub ran */
    CRUMB_STAGE,         /* last stage reached (STAGE_*) */
    CRUMB_FLAGS,         /* DIAG_* timeouts */
    CRUMB_TICKS,         /* GPT ticks counted in the 1 s check */
    CRUMB_MACHINE,
    CRUMB_ATAGS,
    CRUMB_CPSR,
    CRUMB_SCTLR,         /* CP15 c1 control register at entry */
    CRUMB_UART_LSR,
    CRUMB_LCDC_CR,
    CRUMB_LCDC_STATUS,
    CRUMB_GPT_CSR,
    CRUMB_UART_UCR,      /* UART-A UCR after power-up (bit 4 = on) */
    CRUMB_UART_DIV,      /* baud divisor programmed */
    CRUMB_UART_LSR_UP,   /* LSR after power-up (0x60 = idle, alive) */
    CRUMB_SCTLR_MMU,     /* 16: SCTLR after enabling the MMU */
    CRUMB_IRQ_TICKS,     /* GPT ticks counted by the IRQ handler */
    CRUMB_IRQ_COUNT,     /* IRQ exceptions taken */
    CRUMB_IRQ_SPURIOUS,  /* non-GPT sources seen (and masked) */
    CRUMB_LAST_SPURIOUS_IRQ,
    CRUMB_SVC_NUMBER,    /* immediate seen by the SVC handler (0x42) */
    CRUMB_SVC_RESULT,    /* value returned through the SVC */
    CRUMB_FAULT_TYPE,    /* 0xFA00000t if a fatal exception happened */
    CRUMB_FAULT_LR,
    CRUMB_FAULT_SPSR,
    CRUMB_FAULT_FSR,
    CRUMB_FAULT_FAR,
    CRUMB_WDT_CR,        /* 27: watchdog control as armed */
    CRUMB_LOOPS_UNCACHED,/* 28: busy-loop iterations per 256 ticks, caches off */
    CRUMB_LOOPS_CACHED,  /* 29: same with I+D caches on */
    CRUMB_SCTLR_CACHE,   /* 30: SCTLR after enabling caches */
    CRUMB_SD_ERR,        /* 31: (step << 24) | error-status bits, 0 = OK */
    CRUMB_SD_OCR,
    CRUMB_SD_RCA,
    CRUMB_SD_SECTORS,    /* 34: capacity from CSD, 512-byte sectors */
    CRUMB_SD_MBR,        /* 35: partition index | type << 8 | 0x55AA << 16 */
    CRUMB_SD_PART_LBA,
    CRUMB_SD_FAT_GEOM,   /* 37: spc | fats << 8 | fat32 << 16 */
    CRUMB_SD_FS_TYPE_HI, /* 38: "FAT3" */
    CRUMB_SD_FS_TYPE_LO, /* 39: "2   " */
    CRUMB_SD_ROOT_ENTRIES,
    CRUMB_SD_NAME0,      /* 41..43: first root entry, 8.3, raw bytes */
    CRUMB_SD_NAME1,
    CRUMB_SD_NAME2,
    CRUMB_SD_READ_TICKS, /* 44: ticks to read 256 sectors (128 KiB) */
    CRUMB_SD_CAPS,
    CRUMB_SD_CID3,       /* 46: manufacturer / OEM id */
    CRUMB_SD_PRESENT,    /* 47: PRESENT_STATE at init */
    CRUMB_CHAIN_ROM = 46,  /* reuses SD slots: chain runs skip the SD probe */
    CRUMB_CHAIN_SIZE = 47,
    CRUMB_CHAIN_CFG_LEN = 53, /* config bytes staged by kexec_stub (variant uses 48..52) */
};
enum {
    STAGE_ENTRY = 1,
    STAGE_UART,
    STAGE_VARIANT,
    STAGE_INTC,
    STAGE_GPT,
    STAGE_LCDC,
    STAGE_MMU,           /* 7: MMU on, still running */
    STAGE_VECTORS,       /* 8: high vectors + mode stacks installed */
    STAGE_SVC,           /* 9: SVC round trip OK */
    STAGE_IRQ_TICK,      /* 10: 1024 GPT ticks counted by IRQ */
    STAGE_CACHES,        /* 11: I+D caches on, still running */
    STAGE_SD_INIT,       /* 12: SD card initialised (4-bit, ~13 MHz) */
    STAGE_SD_MBR,        /* 13: sector 0 read, MBR parsed */
    STAGE_SD_FAT,        /* 14: FAT boot sector + root dir read */
    STAGE_SD_SPEED,      /* 15: 256-sector read timed */
    STAGE_HOLD_DONE,     /* 16: 5 s hold done on the IRQ tick */
    STAGE_WDT_TEST,      /* 17: (BOOTSTUB_WDT_TEST) waiting for WDT reset */
    STAGE_CHAIN = 0x20,  /* jumped to an EKA2 ROM (kexec_stub chain) */
    STAGE_SD_BOOT = 0x21,/* loaded SYMBIAN.IMG from SD FAT32 and jumped to it */
};
#define DIAG_UART_TIMEOUT  (1u << 0)
#define DIAG_GPT_TIMEOUT   (1u << 1)
#define DIAG_LCDC_TIMEOUT  (1u << 2)
#define DIAG_UART_POWER_TIMEOUT (1u << 3)
#define DIAG_IRQ_TICK_TIMEOUT   (1u << 4)
#define DIAG_SVC_MISMATCH       (1u << 5)
#define DIAG_WDT_NO_RESET       (1u << 6)   /* WDT test fell back to soft reset */
#define DIAG_SD_FAIL            (1u << 7)   /* see CRUMB_SD_ERR */

/* sd.c: polled, read-only SDIO3 driver + MBR/FAT parsing */
struct sd_card {
    uint32_t err;
    uint32_t present_state;
    uint32_t caps;
    uint32_t base_hz;
    uint32_t clock_field;
    uint32_t high_speed;
    uint32_t ocr;
    uint32_t high_capacity;
    uint32_t cid[4];
    uint32_t csd[4];
    uint32_t sectors;
    uint16_t rca;
};
struct fat_info {
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t reserved;
    uint32_t fats;
    uint32_t root_entries;
    uint32_t sectors_per_fat;
    uint32_t root_cluster;
    uint32_t is_fat32;
    uint32_t fs_type_hi;
    uint32_t fs_type_lo;
};
extern struct sd_card bcm_sd;
uint16_t bcm_sd_cmd_reg(unsigned index, unsigned flags);
uint32_t bcm_sd_clock_field(uint32_t base_hz, uint32_t target_hz);
uint32_t bcm_sd_csd_sectors(const uint32_t resp[4]);
int bcm_sd_init(void);
int bcm_sd_read_block(uint32_t lba, uint32_t *buf);
int bcm_sd_read_blocks(uint32_t lba, uint32_t count, uint32_t *buf);
int bcm_mbr_first_partition(const uint8_t *s, uint32_t *type, uint32_t *lba);
int bcm_fat_parse_bpb(const uint8_t *s, struct fat_info *f);
uint32_t bcm_fat_root_lba(uint32_t part_lba, const struct fat_info *f);
uint32_t bcm_fat_dir_scan(const uint8_t *s, uint8_t first_name[11]);
int bcm_fat_find_root_file(uint32_t part_lba, const struct fat_info *f,
                           const uint8_t name11[11], uint32_t *first_cluster,
                           uint32_t *file_size);
int bcm_fat_read_file(uint32_t part_lba, const struct fat_info *f,
                      uint32_t first_cluster, uint32_t file_size,
                      uint8_t *dst, uint32_t max_bytes,
                      void (*progress)(uint32_t done, uint32_t total));

/*
 * Watchdog 2 (BCM21553_WDT_BASE1), the one Linux's bcm_watchdog drives
 * (plat-bcmap/include/plat/reg_wdt.h). One register; every write reloads.
 */
#define BCM21553_WDT_BASE1     0x088A0010u
#define WDT_CR_EN              0x8000u
#define WDT_CR_SRSTEN          0x4000u
#define WDT_CR_CLKS_1HZ        0x0000u
#define WDT_CR_LD_MASK         0x00FFu

/* mach/system.h reboot modes for bcm_soft_reset(). */
#define REBOOT_MODE_NONE      0u
#define REBOOT_MODE_RECOVERY  4u

extern uint32_t bcm_diag_flags;

volatile uint32_t *bcm_reg(uint32_t phys, uint32_t off);

void bcm_crumb(unsigned idx, uint32_t value);
void bcm_crumb_clear(void);

void bcm_uart_putc(char c);
void bcm_uart_puts(const char *s);
void bcm_uart_puthex(uint32_t v);
void bcm_uart_hello(void);
uint32_t bcm_uart_lsr(void);
uint32_t bcm_uart_power_up(void);   /* returns the baud divisor */
uint32_t bcm_uart_divisor(uint32_t n, uint32_t m, uint32_t baud);

void bcm_intc_enable(unsigned irq);

void bcm_gpt_start_1khz(void);
int  bcm_gpt_poll_tick(void);   /* 1 if a tick expired (and was acked) */
uint32_t bcm_gpt_wait_ticks(uint32_t ticks, uint32_t max_polls);

void bcm_lcdc_test_bars(void);
void bcm_lcdc_fill_rect(unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                        uint32_t rgb);
uint32_t bcm_lcdc_cr(void);
uint32_t bcm_lcdc_status(void);

void bcm_soft_reset(uint32_t reboot_mode) __attribute__((noreturn));
void bcm_sd_pinmux(void);
int  bcm_pmu_enable_sd(void);

void bcm_log_init(void);
void bcm_log_putc(char c);
void bcm_chain_jump(uint32_t rom_phys) __attribute__((noreturn));  /* vectors.S */

uint32_t bcm_wdt_start(uint32_t seconds);   /* returns CR value written */
void bcm_wdt_kick(void);
void bcm_wdt_stop_kicking(void);            /* kicks become no-ops */

/* mmu.c / vectors.S */
uint32_t bcm_caches_enable(void);            /* returns SCTLR */
extern volatile uint32_t bcm_irq_ticks;
extern volatile uint32_t bcm_irq_count;
extern volatile uint32_t bcm_irq_spurious;
uint32_t bcm_mmu_section_desc(uint32_t index);
uint32_t bcm_mmu_enable(void);           /* returns SCTLR after enable */
void bcm_vectors_install(void);
void bcm_intc_mask_all(void);
void bcm_irq_enable(void);
void bcm_irq_disable(void);
uint32_t bcm_svc_call(uint32_t a, uint32_t b);
uint32_t bcm_svc_handler(uint32_t number, uint32_t a, uint32_t b);
void bcm_irq_dispatch(void);
void bcm_fatal_exception(uint32_t type, uint32_t lr, uint32_t spsr)
    __attribute__((noreturn));

/* Board-variant hook (weak; the totoro variant overrides it). */
void totoro_init(void);

/* C entry from startup.S: Linux boot protocol r1/r2. */
void bcm_boot_main(uint32_t machine, uint32_t atags);

#endif
