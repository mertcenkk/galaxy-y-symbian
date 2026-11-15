/*
 * MMU, vectors and IRQ dispatch for the native boot stub (bring-up step 2
 * and the interrupt half of step 3/4 in docs/native/assp.md).
 *
 * One level-1 table of 1 MiB sections (ARMv6, SCTLR.XP = 1 format):
 *   - every section identity-mapped as Strongly Ordered (I/O, scratch RAM,
 *     anything we have not classified), execute-never;
 *   - 0x80000000..0x9FFFFFFF identity-mapped as Normal memory (DRAM);
 *   - VA 0xFFF00000 -> PA BCM_VECTOR_SECTION_PA, so the high-vector page
 *     VA 0xFFFF0000 lands at PA BCM_VECTOR_SECTION_PA + 0xF0000.
 * Caches stay off for this milestone; only the translation is new.
 *
 * Original code (MIT).
 */

#include "bcm21553.h"

#define L1_SECTION      0x2u
#define L1_B            (1u << 2)
#define L1_C            (1u << 3)
#define L1_XN           (1u << 4)
#define L1_AP_RW        (3u << 10)     /* AP[1:0] = 11, APX = 0: full access */
#define L1_TEX(x)       ((uint32_t)(x) << 12)

#define SECT_STRONGLY_ORDERED  (L1_SECTION | L1_AP_RW | L1_XN)
#define SECT_NORMAL_WB         (L1_SECTION | L1_AP_RW | L1_TEX(1) | L1_C | L1_B)

#define SCTLR_M   (1u << 0)
#define SCTLR_V   (1u << 13)

#define DRAM_WINDOW_START  0x800u      /* section index of 0x80000000 */
#define DRAM_WINDOW_END    0xA00u      /* exclusive: 0xA0000000 */

static uint32_t l1_table[4096] __attribute__((aligned(16384)));

/* Separate stacks for IRQ/ABT/UND/FIQ (4 x 1 KiB). */
static uint8_t mode_stacks[4 * 1024] __attribute__((aligned(8)));

volatile uint32_t bcm_irq_ticks;
volatile uint32_t bcm_irq_count;
volatile uint32_t bcm_irq_spurious;

extern const uint32_t bcm_vector_table[];
extern const uint32_t bcm_vector_table_end[];
extern void bcm_mode_stacks_init(void *top);

uint32_t bcm_mmu_section_desc(uint32_t index)
{
    if (index == 0xFFFu) {
        return (BCM_VECTOR_SECTION_PA & 0xFFF00000u) | SECT_NORMAL_WB;
    }
    if (index >= DRAM_WINDOW_START && index < DRAM_WINDOW_END) {
        return (index << 20) | SECT_NORMAL_WB;
    }
    return (index << 20) | SECT_STRONGLY_ORDERED;
}

uint32_t bcm_mmu_enable(void)
{
    uint32_t i, sctlr;

    for (i = 0; i < 4096u; i++) {
        l1_table[i] = bcm_mmu_section_desc(i);
    }

    __asm__ volatile(
        "mov  r0, #0\n"
        "mcr  p15, 0, r0, c7, c10, 4\n"   /* drain write buffer */
        "mcr  p15, 0, r0, c2, c0, 2\n"    /* TTBCR = 0: TTBR0 only */
        "mcr  p15, 0, %0, c2, c0, 0\n"    /* TTBR0 = table, no walk caching */
        "mov  r0, #1\n"
        "mcr  p15, 0, r0, c3, c0, 0\n"    /* DACR: domain 0 = client */
        "mov  r0, #0\n"
        "mcr  p15, 0, r0, c8, c7, 0\n"    /* invalidate unified TLB */
        :
        : "r"((uint32_t)l1_table)
        : "r0", "memory");

    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    sctlr |= SCTLR_M | SCTLR_V;
    __asm__ volatile(
        "mcr  p15, 0, %0, c1, c0, 0\n"
        "mov  r0, #0\n"
        "mcr  p15, 0, r0, c7, c5, 4\n"    /* prefetch flush */
        :
        : "r"(sctlr)
        : "r0", "memory");

    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    return sctlr;
}

#define SCTLR_C   (1u << 2)
#define SCTLR_I   (1u << 12)

/*
 * I + D caches on. Safe here because: DRAM is the only cacheable region
 * (I/O, scratch RAM and the breadcrumb are Strongly Ordered), the page
 * table walk is uncached (TTBR0 RGN = 0) and the table is never changed
 * after this point, and nothing does DMA yet (LCDC is PIO).
 */
uint32_t bcm_caches_enable(void)
{
    uint32_t sctlr;

    __asm__ volatile(
        "mov  r0, #0\n"
        "mcr  p15, 0, r0, c7, c10, 4\n"   /* drain write buffer */
        "mcr  p15, 0, r0, c7, c7, 0\n"    /* invalidate I + D caches */
        "mcr  p15, 0, r0, c7, c5, 6\n"    /* flush BTAC */
        "mcr  p15, 0, r0, c8, c7, 0\n"    /* invalidate TLBs */
        :
        :
        : "r0", "memory");
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    sctlr |= SCTLR_C | SCTLR_I;
    __asm__ volatile(
        "mcr  p15, 0, %0, c1, c0, 0\n"
        "mov  r0, #0\n"
        "mcr  p15, 0, r0, c7, c5, 4\n"    /* prefetch flush */
        :
        : "r"(sctlr)
        : "r0", "memory");
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    return sctlr;
}

void bcm_vectors_install(void)
{
    volatile uint32_t *dst = (volatile uint32_t *)0xFFFF0000u;
    const uint32_t *src = bcm_vector_table;

    while (src < bcm_vector_table_end) {
        *dst++ = *src++;
    }
    __asm__ volatile(
        "mov  r0, #0\n"
        "mcr  p15, 0, r0, c7, c10, 4\n"   /* drain write buffer */
        "mcr  p15, 0, r0, c7, c5, 0\n"    /* invalidate I-cache */
        "mcr  p15, 0, r0, c7, c5, 6\n"    /* flush BTAC */
        :
        :
        : "r0", "memory");

    bcm_mode_stacks_init(mode_stacks + sizeof(mode_stacks));
}

/* ---- INTC ---------------------------------------------------------- */

#define INTC_BANK0  0x000u
#define INTC_BANK1  0x100u
#define INTC_BANK2  0x180u
#define INTC_IMR    0x000u
#define INTC_ICR    0x008u
#define INTC_IMSR   0x00Cu

static const uint32_t intc_bank[3] = { INTC_BANK0, INTC_BANK1, INTC_BANK2 };

void bcm_intc_mask_all(void)
{
    unsigned b;

    for (b = 0; b < 3u; b++) {
        *bcm_reg(BCM21553_INTC_BASE, intc_bank[b] + INTC_IMR) = 0u;
        *bcm_reg(BCM21553_INTC_BASE, intc_bank[b] + INTC_ICR) = 0xFFFFFFFFu;
    }
}

static void intc_ack(unsigned irq)
{
    *bcm_reg(BCM21553_INTC_BASE, intc_bank[irq / 32u] + INTC_ICR) =
        1u << (irq % 32u);
}

static void gpt_ack_all(void)
{
    uint32_t isr = *bcm_reg(BCM21553_GPTIMER_BASE, GPT_ISR);
    unsigned n;

    for (n = 0; n < GPT_NUM; n++) {
        if (isr & (1u << n)) {
            *bcm_reg(BCM21553_GPTIMER_BASE, GPT_CSR(n)) |= GPT_CSR_INT_FLAG;
            if (n == GPT_TICK_CHANNEL) {
                bcm_irq_ticks++;
                if ((bcm_irq_ticks & 1023u) == 0u) {
                    bcm_wdt_kick();     /* ~1 s, well inside the timeout */
                }
            }
        }
    }
}

/* Called from exc_irq with IRQs masked. Level-triggered, as Linux. */
void bcm_irq_dispatch(void)
{
    unsigned b;

    bcm_irq_count++;
    for (b = 0; b < 3u; b++) {
        uint32_t st = *bcm_reg(BCM21553_INTC_BASE, intc_bank[b] + INTC_IMSR);
        while (st) {
            unsigned bit = 31u - (unsigned)__builtin_clz(st);
            unsigned irq = b * 32u + bit;

            st &= ~(1u << bit);
            if (irq == IRQ_GPT1) {
                gpt_ack_all();          /* source first, then INTC */
                intc_ack(irq);
            } else {
                /* Unexpected source: mask it so it can't storm. */
                *bcm_reg(BCM21553_INTC_BASE, intc_bank[b] + INTC_IMR) &=
                    ~(1u << bit);
                intc_ack(irq);
                bcm_irq_spurious++;
                bcm_crumb(CRUMB_LAST_SPURIOUS_IRQ, irq);
            }
        }
    }
}

/* ---- SVC / faults -------------------------------------------------- */

uint32_t bcm_svc_handler(uint32_t number, uint32_t a, uint32_t b)
{
    bcm_crumb(CRUMB_SVC_NUMBER, number);
    return (number << 16) ^ (a + b);
}

void bcm_fatal_exception(uint32_t type, uint32_t lr, uint32_t spsr)
{
    uint32_t dfsr, dfar, ifsr;

    __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(dfsr));
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(dfar));
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(ifsr));
    bcm_crumb(CRUMB_FAULT_TYPE, 0xFA000000u | type);
    bcm_crumb(CRUMB_FAULT_LR, lr);
    bcm_crumb(CRUMB_FAULT_SPSR, spsr);
    bcm_crumb(CRUMB_FAULT_FSR, type == 3u ? ifsr : dfsr);
    bcm_crumb(CRUMB_FAULT_FAR, dfar);
    bcm_uart_puts("FATAL exception ");
    bcm_uart_puthex(type);
    bcm_uart_puts(" at ");
    bcm_uart_puthex(lr);
    bcm_uart_puts("\n");
    bcm_soft_reset(REBOOT_MODE_RECOVERY);
}
