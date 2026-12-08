/*
 * TI AM3517/OMAP3530 PowerVR SGX530 register-level stub.
 *
 * This is NOT a 3D GPU emulation. TI's own TRM (SPRUGR0C chapter 11)
 * explicitly treats SGX as a third-party black box -- it documents
 * only the 64KB register window's base address (0x5000_0000), its
 * IRQ line (SGX_IRQ -> MPU INTC line 21), and PRCM clock/reset wiring;
 * no internal register layout. Everything modeled here instead comes
 * from decompiling the real `pvrsrvd` kernel-services daemon
 * (extracted from QNX/GM_Volt_22222221/fs0.img via the from-scratch
 * QNX6 reader built alongside emulation_QNX/scripts/format_qnx6.py --
 * see investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03, "SGX
 * register-level stub, milestone 1" for the full derivation).
 *
 * What's real (confirmed against pvrsrvd's own decompiled bring-up
 * sequence, which matches the public PowerVR SGX DDK's well-known
 * `EUR_CR_*` register names):
 * - EUR_CR_CORE_REVISION (0x014): read once at bring-up and logged
 *   ("SGX revision = %u.%u.%u", decoded as bits [23:16].[15:8].[7:0]
 *   -- FUN_0011bbb4 in pvrsrvd). No comparison against the read value
 *   was found anywhere in pvrsrvd/libsrv_um.so (searched for the
 *   PVRSRV_ERROR_CORE_REVISION_MISMATCH error's trigger site and
 *   found none referencing a literal revision constant), so the
 *   specific value returned here is NOT independently confirmed
 *   against real silicon -- it's a plausible SGX530 revision chosen
 *   because nothing in the real driver appears to validate it.
 * - EUR_CR_SOFT_RESET (0x080): written 0 as the final step of the
 *   reset sequence (FUN_00118de0) -- plain store, no side effect
 *   modeled.
 * - EUR_CR_BIF_CTRL (0xc00), EUR_CR_BIF_BANK_SET (0xc84): plain
 *   stores/reads -- FUN_00118de0 saves/restores EUR_CR_BIF_BANK_SET
 *   around a fault-recovery loop.
 * - EUR_CR_BIF_INT_STAT (0xc04), EUR_CR_BIF_FAULT (0xc08): always
 *   read 0 (no faults) -- the real driver's fault-recovery loop in
 *   FUN_00118de0 (`while (read(0xc04) & 0x3fff) { ... }`) is written
 *   to be a no-op when there's nothing to recover, which is exactly
 *   what reading 0 produces.
 * - EUR_CR_EVENT_STATUS (0x130)/EUR_CR_EVENT_HOST_CLEAR (0x134) and
 *   EUR_CR_EVENT_STATUS2 (0x118, offset named by convention with
 *   0x130/0x134 -- EUR_CR_EVENT_HOST_CLEAR2 at 0x114) /offset 0x12c
 *   (read alongside 0x130 in FUN_00118344's "is SGX already active"
 *   check): always read 0 (no pending events) -- so that check always
 *   reports "not active", which routes bring-up through the full
 *   FUN_00118de0 reset path every time, the simplest consistent
 *   behavior.
 * - Two unnamed "activity counter" registers at 0xb10/0xb1c: read as a
 *   pair, XORed together, and compared against the previous poll's
 *   XOR by pvrsrvd's periodic lockup watchdog ("SGXOSTimer",
 *   FUN_0011889c) -- six consecutive polls with no change triggers a
 *   real `slogf(..., "SGXOSTimer: sgx locks up, reset it!!!")` and a
 *   full forced reset-and-reboot of the EDM. **Confirmed as a real
 *   problem empirically, not just by reading the decompile**: with
 *   these two registers returning a constant 0 (as any other
 *   not-individually-modeled register does here), a real boot test
 *   showed exactly this false-positive lockup/reset loop firing
 *   after the EDM boot handshake succeeded. Modeled as a free-running
 *   counter tied to QEMU_CLOCK_VIRTUAL (not wall-clock, matching this
 *   project's standing -icount determinism rule) so the watchdog
 *   always sees *something* change between polls, same as any real,
 *   merely-idle piece of silicon would -- this says nothing about
 *   what the registers actually count on real hardware, only that
 *   they're not static.
 * - EUR_CR_BIF_OP_PENDING (0xca8, name unconfirmed): polled directly
 *   (plain pointer dereference into the mmap'd register space, not
 *   through pvrsrvd's usual read-helper -- FUN_00118d70:
 *   `FUN_0010edd0(base+0xca8, 0, 0xff, 50, 10000)`, i.e. "wait for
 *   bits [7:0] to read 0") right after toggling EUR_CR_BIF_CTRL bit 3
 *   (value 8) on and off -- a classic "kick off a BIF cache
 *   invalidate, then wait for it to finish" sequence. Always reading 0
 *   here (nothing ever sets a bit) means this wait already succeeds
 *   immediately, which is correct real-hardware behavior for "no
 *   pending BIF operation."
 *
 * EUR_CR_EVENT_KICK (0xac8) is a general-purpose "doorbell" -- write 1
 * to tell the EDM something is ready. It has (at least) two real
 * callers in `pvrsrvd`, confirmed via the decompiled call graph:
 * - `FUN_001186ec`: the boot/reset handshake -- one-time at bring-up,
 *   and again any time pvrsrvd's own watchdogs (`SGXOSTimer`,
 *   `SGX_MISRHandler`) decide the EDM has locked up. SOLVED (see
 *   milestone 2 below) -- this stub now genuinely satisfies this
 *   handshake rather than leaving it to time out.
 * - `FUN_001192e0`: the real, ongoing circular-command-buffer (CCB)
 *   job-submission routine -- builds a command descriptor, places it
 *   in a ring at a *host-process* base address, advances a wrapping
 *   write-pointer, then rings this same doorbell. Confirmed via
 *   disassembly that this call is non-blocking (kicks and returns
 *   immediately -- `bl 0x001024f4` straight into the function
 *   epilogue, no polling loop at the call site), meaning real
 *   hardware signals job *completion* asynchronously, almost
 *   certainly via the "SGX ISR" interrupt pvrsrvd registers during
 *   bring-up (`SGX_IRQ` / MPU INTC line 21, already wired in
 *   `hw/arm/omap3.c`) rather than another memory flag. NOT YET
 *   modeled -- every write from this call site still falls through to
 *   the ordinary LOG_UNIMP path below. This is milestone 3: model
 *   enough of the CCB protocol (at minimum, firing the SGX IRQ after
 *   each kick) for `pvrsrvd` to see jobs as completing.
 *
 * Milestone 2 (EDM boot/reset handshake): `FUN_001186ec` polls a
 * *host-process* memory flag (`puVar4 = **(void**)(ctx+0x7c8)`, not a
 * register) for bit 0 after the kick -- real hardware would set this
 * via bus-mastering DMA once the EDM's own onboard microcontroller
 * actually executed its boot microcode, which isn't modeled here at
 * all. Solved empirically rather than by more static guessing: Ghidra
 * disassembly (not just the decompile -- macOS's bundled `objdump`
 * can't handle this QNX ARM ELF, "invalid section index: 32") showed
 * the flag's guest-virtual address is loaded into `r6` once at
 * function entry and stays live, unmodified, through to the kick
 * instruction and the wait call right after it -- an ordinary AAPCS
 * callee-saved register. Since `current_cpu` inside this device
 * model's MMIO callback is always the exact vCPU executing the STR
 * instruction that triggered the callback, its live register file and
 * MMU state are exactly right for `cpu_memory_rw_debug()` to resolve
 * and write that address directly -- confirmed empirically (a real
 * boot showed `*r6 == 0` at exactly this instant, matching `pvrsrvd`
 * zeroing it immediately before the kick). The ARM return-address
 * register (`lr`) at the moment of the write uniquely identifies which
 * `bl 0x001024f4` call site is firing (that helper is a trivial
 * 3-instruction leaf -- add/str/bx lr -- so `lr` can't have been
 * clobbered since the outer call), which is how this is kept scoped
 * to exactly `FUN_001186ec`'s kick and never misfires on
 * `FUN_001192e0`'s unrelated job kicks. Full derivation in
 * investigations/qnx-panasonic-emulation/LOG.md, 2026-12-03, "SGX
 * register-level stub, milestone 2".
 *
 * All of this is deliberately specific to this exact compiled
 * `pvrsrvd` binary -- register allocation and the resulting return
 * addresses are compiler decisions, not ABI guarantees, so this would
 * need re-deriving against a different build.
 *
 * Milestone 4.5 (naming/modeling the rest of boot's one-time register
 * writes): every register below was previously only logged via
 * LOG_UNIMP ("not yet modeled") because nothing in the traced pvrsrvd
 * code paths ever reads them back -- but "nothing reads it back (in
 * the one boot path we have traced)" is not the same claim as "this
 * register does nothing on real hardware", and these are given real
 * names/behavior here rather than left as unexplained noise. Found by
 * cross-referencing public/leaked PowerVR SGX DDK register headers
 * (the `EUR_CR_` naming convention, same family already confirmed
 * above for CORE_REVISION/SOFT_RESET/BIF_.../EVENT_...) against two
 * independent sources that agree with each other at the exact same
 * byte offsets:
 *   - a reverse-engineered SGX544 register-list datasheet
 *     (pvrsgx-hwdoc), and
 *   - `pvrsgx_regs.h` in github.com/The1TrueJoe/powervr_sgx, an
 *     Imagination-GPLv2-derived header generated from their own
 *     `sgx545defs.h`.
 * SGX544/545 are later silicon revisions than our SGX530, so their
 * offsets are NOT assumed correct by default -- each one below was
 * only kept if it *also* matches something we can independently
 * check: either our own decompile-confirmed offset for a different
 * register (EUR_CR_CLKGATECTL at 0x0 lines up with
 * EUR_CR_CORE_REVISION already confirmed at 0x014, both in the same
 * low "common core" register group), or a real SGX530-class hardware
 * register dump (a TI E2E forum `pvrsrvctl --dump-debug --force-regs`
 * capture from an actual OMAP3-family SGX530 chip) that shows the
 * *exact* same value at that offset as the name predicts
 * (0x00222220 at offset 0x0, matching CLKGATECTL's expected
 * clock-gate bitmask shape). A third source -- a markdown doc in that
 * same GitHub repo specifically claiming to document SGX530 -- was
 * investigated and REJECTED: it cites a `sgx530defs.h` file that
 * does not exist in the repo (404 on every branch), and its claimed
 * CORE_ID/CORE_REVISION offsets (0x010/0x014) contradict the repo's
 * own real generated header (0x01c/0x020, because that header is
 * admittedly derived from SGX545, not SGX530) -- i.e. it is an
 * unverifiable secondary claim that happened to agree with us on some
 * things and disagree with its own repo on others, so nothing from it
 * ALONE is trusted here, only offsets corroborated elsewhere too.
 *
 * - EUR_CR_CLKGATECTL (0x000): a plain clock-gating control bitmask
 *   for SGX's internal functional-unit clocks. Plain store/read is
 *   the functionally-correct model here, same reasoning as
 *   EUR_CR_BIF_CTRL above -- we do not simulate internal clock trees,
 *   so there's no gating behavior *to* model, only the register's
 *   storage.
 * - EUR_CR_EVENT_HOST_ENABLE2 (0x110): the natural third member of
 *   the bank-2 interrupt-source trio alongside the already-modeled
 *   EUR_CR_EVENT_HOST_CLEAR2 (0x114) and EUR_CR_EVENT_STATUS2 (0x118)
 *   -- an enable/mask register for which bank-2 event sources can
 *   raise SGX_IRQ. Plain store/read: we do not model EVENT_STATUS2 as
 *   ever having a pending bit to mask (see file comment, always reads
 *   0), so the enable mask has nothing to gate yet either.
 * - EUR_CR_USE_CODE_BASE(n), n=0..15 (0xa0c + 4*n, i.e. 0xa0c-0xa48):
 *   a 16-entry table of USE (Universal Shading Engine -- SGX's
 *   programmable shader core) microcode base addresses, one per
 *   USE pipe/context slot. Plain store/read is correct: we don't
 *   execute any real USE microcode (that's real 3D/TA rendering,
 *   still future work -- see milestone 5 in STATUS.md), so there's
 *   nothing to *do* with a code base address yet beyond remembering
 *   what the driver configured.
 * - EUR_CR_PDS_EXEC_BASE (0xab8): equivalent base-address register
 *   for the PDS (Pixel/Parameter Dispatch Shader) unit's execution
 *   code. Same reasoning as USE_CODE_BASE -- plain store/read.
 * - EUR_CR_EVENT_KICKER (0xac4), EUR_CR_EVENT_TIMER (0xacc): auxiliary
 *   registers in the same doorbell/event family as EUR_CR_EVENT_KICK
 *   (0xac8, sandwiched directly between them) -- not yet exercised by
 *   any pvrsrvd code path we have traced, so their real triggered
 *   behavior is not confirmed, but they are genuinely plain
 *   general-purpose control/threshold registers on real hardware, not
 *   something requiring a fabricated side effect in the absence of
 *   evidence.
 *
 * Deliberately still NOT modeled/named, because no source (not our
 * own decompile, not the TRM, not either external register reference
 * above) gives any real evidence of purpose: 0x13c, 0x4e8, 0x804,
 * 0xa58, 0xa68, 0xa6c, 0xa70, 0xa78, 0xa7c, 0xa80, 0xabc, 0xb30. These
 * remain logged via LOG_UNIMP rather than guessed at.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/arm/omap.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "target/arm/cpu.h"
#include "system/address-spaces.h"
#include "exec/cpu-common.h"

OBJECT_DECLARE_SIMPLE_TYPE(Omap3SgxState, OMAP3_SGX)

#define OMAP3_SGX_REGION_SIZE 0x10000  /* TRM-documented: 64KB, 0x5000_0000-0x5000_FFFF */

struct Omap3SgxState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    uint32_t regs[OMAP3_SGX_REGION_SIZE / 4];
};

/*
 * Temporary: log every single read/write to this region (not just the
 * unmodeled ones LOG_UNIMP already catches) so we can see the full
 * in/out traffic pattern after the EDM kick (offset 0xac8) -- is the
 * guest still polling, did it give up, is it waiting on something we
 * haven't noticed. Strip before commit unless still actively
 * debugging -- see investigations/qnx-panasonic-emulation/PROCESS.md's
 * debug instrumentation convention (same pattern as DSS_DEBUG in
 * hw/display/omap_dss.c).
 */
#define SGX_DEBUG 0

/* Chatty per-sync / per-writeback tracing, only with SGX_DEBUG. */
#define SGX_TRACE(...) \
    do { if (SGX_DEBUG) { fprintf(stderr, __VA_ARGS__); } } while (0)

#define EUR_CR_CLKGATECTL        0x000  /* see milestone 4.5 in file comment */
#define EUR_CR_CORE_REVISION     0x014
#define EUR_CR_SOFT_RESET        0x080
#define EUR_CR_EVENT_HOST_ENABLE2 0x110 /* see milestone 4.5 in file comment */
#define EUR_CR_EVENT_HOST_CLEAR2 0x114
#define EUR_CR_EVENT_STATUS2     0x118
#define EUR_CR_EVENT_ACTIVE_MASK 0x12c  /* name unconfirmed; read alongside 0x130 in the "already active" check */
#define EUR_CR_EVENT_STATUS      0x130
#define EUR_CR_EVENT_HOST_CLEAR  0x134
/* USE microcode base addresses, one per pipe/context slot -- see milestone 4.5 */
#define EUR_CR_USE_CODE_BASE_FIRST 0xa0c
#define EUR_CR_USE_CODE_BASE_LAST  0xa48  /* 0xa0c + 4*15 */
#define EUR_CR_PDS_EXEC_BASE     0xab8  /* see milestone 4.5 in file comment */
#define EUR_CR_EVENT_KICKER      0xac4  /* see milestone 4.5 in file comment */
#define EUR_CR_EVENT_TIMER       0xacc  /* see milestone 4.5 in file comment */
#define EUR_CR_BIF_CTRL          0xc00
#define EUR_CR_BIF_INT_STAT      0xc04
#define EUR_CR_BIF_FAULT         0xc08
#define EUR_CR_BIF_BANK_SET      0xc84
#define EUR_CR_BIF_OP_PENDING    0xca8  /* name unconfirmed; "wait for bits[7:0]==0" after a BIF_CTRL bit-3 toggle */
#define EUR_CR_ACTIVITY1         0xb10  /* names unconfirmed; the SGXOSTimer lockup-watchdog's XORed pair, see file comment */
#define EUR_CR_ACTIVITY2         0xb1c

/*
 * EUR_CR_EVENT_KICK (0xac8): understood but NOT yet acted on (see file
 * comment) -- the general-purpose "go" doorbell for both the one-time
 * EDM boot request and every later job submission. Logged via
 * LOG_UNIMP like any other unimplemented register rather than given
 * special-cased behavior, since we don't yet do anything useful with
 * it -- named here only so the LOG_UNIMP line and any future code
 * referencing it are self-documenting.
 */
#define EUR_CR_EVENT_KICK        0xac8

/*
 * Plausible SGX530 core revision -- NOT independently confirmed (see
 * file comment above). Encoded the same way pvrsrvd decodes it:
 * bits [23:16]=major, [15:8]=minor, [7:0]=maintenance.
 */
#define SGX530_CORE_REVISION    0x00010205  /* "SGX revision = 1.2.5" */

static bool omap3_sgx_reg_modeled(hwaddr aligned)
{
    switch (aligned) {
    case EUR_CR_CLKGATECTL:
    case EUR_CR_CORE_REVISION:
    case EUR_CR_SOFT_RESET:
    case EUR_CR_EVENT_HOST_ENABLE2:
    case EUR_CR_EVENT_HOST_CLEAR2:
    case EUR_CR_EVENT_STATUS2:
    case EUR_CR_EVENT_ACTIVE_MASK:
    case EUR_CR_EVENT_STATUS:
    case EUR_CR_EVENT_HOST_CLEAR:
    case EUR_CR_PDS_EXEC_BASE:
    case EUR_CR_EVENT_KICKER:
    case EUR_CR_EVENT_TIMER:
    case EUR_CR_BIF_CTRL:
    case EUR_CR_BIF_INT_STAT:
    case EUR_CR_BIF_FAULT:
    case EUR_CR_BIF_BANK_SET:
    case EUR_CR_BIF_OP_PENDING:
    case EUR_CR_ACTIVITY1:
    case EUR_CR_ACTIVITY2:
        return true;
    default:
        /* GNU case-range: aligned is always a multiple of 4 (addr & ~3),
         * so this matches exactly EUR_CR_USE_CODE_BASE_FIRST..LAST in
         * steps of 4, no gaps in that contiguous 16-entry table. */
        if (aligned >= EUR_CR_USE_CODE_BASE_FIRST &&
            aligned <= EUR_CR_USE_CODE_BASE_LAST) {
            return true;
        }
        return false;
    }
}

static uint64_t omap3_sgx_read(void *opaque, hwaddr addr, unsigned size)
{
    Omap3SgxState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v;

    if (aligned == EUR_CR_CORE_REVISION) {
        v = SGX530_CORE_REVISION;
    } else if (aligned == EUR_CR_ACTIVITY1 || aligned == EUR_CR_ACTIVITY2) {
        /* free-running, tied to virtual time -- see file comment */
        v = (uint32_t) qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    } else {
        /*
         * Every status/fault register modeled above always reads 0
         * (reset already clears s->regs to 0, and nothing here ever
         * sets a bit in one) -- see file comment for why that's the
         * correct behavior for each of them specifically.
         */
        v = s->regs[aligned / 4];
    }

    if (!omap3_sgx_reg_modeled(aligned)) {
        qemu_log_mask(LOG_UNIMP,
                      "omap3_sgx: unimplemented read  off=0x%04x "
                      "(SGX EDM/3D pipeline not yet modeled)\n",
                      (unsigned) aligned);
    }

#if SGX_DEBUG
    /*
     * 0xb10/0xb1c (the lockup-watchdog's free-running activity
     * counters) are read on every single SGXOSTimer tick for as long
     * as the guest is up -- logging them drowns out everything else.
     */
    if (aligned != EUR_CR_ACTIVITY1 && aligned != EUR_CR_ACTIVITY2) {
        fprintf(stderr, "SGX_DEBUG: READ  off=0x%04x (abs=0x%08lx) size=%u "
                "-> val=0x%08x%s\n",
                (unsigned) aligned, (unsigned long) (0x50000000 + aligned), size,
                (unsigned) v, omap3_sgx_reg_modeled(aligned) ? "" : "  [unmodeled]");
    }
#endif

    if (size != 4) {
        v >>= (addr & 3) << 3;
    }
    return v;
}

/*
 * Guest-memory helpers for emulating what the (unemulated) SGX uKernel
 * would write into host memory on job completion. current_cpu is
 * pvrsrvd's own vCPU at the 0xac8 store, so these use its MMU context.
 * All return 0 on success, like cpu_memory_rw_debug().
 */
static int sgx_rd32(uint32_t va, uint32_t *out)
{
    return cpu_memory_rw_debug(current_cpu, va, (uint8_t *) out, 4, false);
}

static int sgx_wr32(uint32_t va, uint32_t val)
{
    return cpu_memory_rw_debug(current_cpu, va, (uint8_t *) &val, 4, true);
}

/*
 * Walk the SGX MMU: BIF_DIR_LIST_BASE0 (reg 0xc84) -> PD (1024 x 4B, one
 * entry per 4MB) -> PT (1024 x 4B, one entry per 4KB page). Entry layout
 * used by the DDK: bit0 valid, address in bits 31:4 (page aligned).
 * Returns 0 and sets *pa on success.
 */
static int sgx_mmu_walk(Omap3SgxState *s, uint32_t devva, uint32_t *pa)
{
    uint32_t pd = s->regs[0xc84 / 4] & 0xfffff000, pde = 0, pte = 0;

    if (!pd) {
        return -1;
    }
    if (address_space_read(&address_space_memory, pd + 4 * (devva >> 22),
                           MEMTXATTRS_UNSPECIFIED, &pde, 4) != MEMTX_OK ||
        !(pde & 1)) {
        return -2;
    }
    if (address_space_read(&address_space_memory,
                           (pde & 0xfffff000) + 4 * ((devva >> 12) & 0x3ff),
                           MEMTXATTRS_UNSPECIFIED, &pte, 4) != MEMTX_OK ||
        !(pte & 1)) {
        return -3;
    }
    *pa = (pte & 0xfffff000) | (devva & 0xfff);
    return 0;
}

/* Perform one uKernel writeback: *devVA := value (via the SGX MMU). */
static void sgx_writeback(Omap3SgxState *s, const char *what, uint32_t dv, uint32_t val)
{
    uint32_t pa = 0, old = 0;
    int rc = dv ? sgx_mmu_walk(s, dv, &pa) : -9;

    if (rc == 0) {
        address_space_read(&address_space_memory, pa, MEMTXATTRS_UNSPECIFIED, &old, 4);
        address_space_write(&address_space_memory, pa, MEMTXATTRS_UNSPECIFIED, &val, 4);
    }
    SGX_TRACE("SGX_DEBUG:   %s writeback devVA=0x%08x value=0x%x walk rc=%d "
              "pa=0x%08x old=0x%x\n", what, dv, val, rc, pa, old);
}

/*
 * Mark one kernel sync info "idle": Complete := Pending for both the
 * write and read op counters. S is the kernel sync info (S[0] = host
 * pointer to SYNC_DATA {WriteOpsPending, WriteOpsComplete,
 * ReadOpsPending, ReadOpsComplete}). pvrsrvd already incremented the
 * Pending counters before the kick, so this is exactly what the real
 * uKernel's completion writes amount to. S may be 0 (unused slot).
 */
static void sgx_sync_done(uint32_t S)
{
    uint32_t sd, wp, wc, rp, rc;

    if (!S) {
        return;
    }
    if (sgx_rd32(S, &sd) || !sd) {
        fprintf(stderr, "SGX_DEBUG:   sync S=0x%08x -- cannot read S[0] "
                "(SYNC_DATA ptr) or it is NULL\n", S);
        return;
    }
    if (sgx_rd32(sd + 0, &wp) || sgx_rd32(sd + 4, &wc) ||
        sgx_rd32(sd + 8, &rp) || sgx_rd32(sd + 0xc, &rc)) {
        fprintf(stderr, "SGX_DEBUG:   sync S=0x%08x sd=0x%08x -- cannot "
                "read SYNC_DATA\n", S, sd);
        return;
    }
    SGX_TRACE("SGX_DEBUG:   sync S=0x%08x sd=0x%08x  W pend=%u "
              "compl=%u  R pend=%u compl=%u  -> compl := pend\n",
              S, sd, wp, wc, rp, rc);
    sgx_wr32(sd + 4, wp);
    sgx_wr32(sd + 0xc, rp);
}

static void omap3_sgx_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    Omap3SgxState *s = opaque;
    hwaddr aligned = addr & ~3;
    uint32_t v = value;

    if (size != 4) {
        int shift = (addr & 3) << 3;
        uint32_t mask = (size == 1 ? 0xff : 0xffff) << shift;

        v = (s->regs[aligned / 4] & ~mask) | ((v << shift) & mask);
    }

    if (!omap3_sgx_reg_modeled(aligned)) {
        qemu_log_mask(LOG_UNIMP,
                      "omap3_sgx: unimplemented write off=0x%04x val=0x%08x "
                      "(SGX EDM/3D pipeline not yet modeled)\n",
                      (unsigned) aligned, v);
    }

#if SGX_DEBUG
    fprintf(stderr, "SGX_DEBUG: WRITE off=0x%04x (abs=0x%08lx) size=%u "
            "<- val=0x%08x%s\n",
            (unsigned) aligned, (unsigned long) (0x50000000 + aligned), size,
            (unsigned) v, omap3_sgx_reg_modeled(aligned) ? "" : "  [unmodeled]");
#endif

    /*
     * EUR_CR_EVENT_KICK, EDM boot-handshake call site ONLY (not every
     * write to this register -- see below for how those are told
     * apart): the general-purpose `bl 0x001024f4` register-write
     * helper used everywhere in pvrsrvd always returns to its own
     * caller's next instruction, so the return address on the stack
     * (LR at the moment this helper performs the actual store, which
     * it does without branching again first) uniquely identifies
     * *which call site* in pvrsrvd issued this particular write --
     * confirmed via Ghidra disassembly that `bl 0x001024f4` at
     * `0x00118790`, inside `FUN_001186ec` (the boot/reset-recovery
     * handshake function), always returns to `0x00118794`. This is
     * the ONLY call site this stub acts on; any other `0xac8` write
     * (in particular `FUN_001192e0`'s per-job kicks, called from
     * entirely different code) has a different LR and falls through
     * to the ordinary LOG_UNIMP path below like any other
     * not-yet-modeled access.
     *
     * At that call site, the value of `puVar4` (the host-process
     * buffer `FUN_0010edd0` polls afterward,
     * `**(undefined4 **)(ctx+0x7c8)`) is live in r6, a callee-saved
     * AAPCS register loaded once at function entry and still
     * unmodified at this point (confirmed via disassembly -- survives
     * two intervening calls). `current_cpu` here is guaranteed to be
     * pvrsrvd's own vCPU context (it's the CPU executing the STR
     * instruction that triggered this MMIO callback), so its live
     * register file and active MMU state are exactly right for
     * `cpu_memory_rw_debug` to resolve that guest-virtual address
     * correctly -- confirmed empirically: a real boot showed
     * `*puVar4 == 0` at exactly this instant, matching pvrsrvd
     * zeroing it immediately before the kick
     * (investigations/qnx-panasonic-emulation/LOG.md has the full
     * derivation, including why this is deliberately specific to this
     * exact compiled `pvrsrvd` binary -- register allocation is a
     * compiler decision, not an ABI guarantee, so this is a targeted
     * one-off unblock, not a general mechanism).
     *
     * We set bit 0 there ourselves, simulating "the EDM finished
     * booting/resetting instantly" -- real hardware would do this via
     * bus-mastering DMA once its onboard microcontroller actually
     * executed its boot microcode, which we don't model at all. This
     * correctly covers EVERY call through this one call site over
     * pvrsrvd's lifetime, not just the first -- confirmed via the
     * decompiled call graph that this site has exactly two real
     * callers: an ordinary power-state-transition handler exercised
     * during normal startup (which is why a *second*, legitimate kick
     * was observed shortly after the first in testing -- not a bug),
     * and the genuine lockup-recovery path triggered by pvrsrvd's own
     * watchdogs (`SGXOSTimer`/`SGX_MISRHandler`, both logging "sgx
     * locks up, reset it!!!" before calling here) -- which this stub
     * will now also satisfy correctly if it ever fires, rather than
     * silently timing out.
     */
    if (aligned == EUR_CR_EVENT_KICK && current_cpu) {
        CPUARMState *env = cpu_env(current_cpu);

        if (env->regs[14] == 0x00118794) {
            uint32_t puVar4_vaddr = env->regs[6];
            uint32_t ack = 1;
            int rc = cpu_memory_rw_debug(current_cpu, puVar4_vaddr,
                                         (uint8_t *) &ack, 4, true);

            fprintf(stderr, "SGX_DEBUG: EDM boot/reset kick -- wrote ack "
                    "bit to r6 (puVar4) = 0x%08x, rc=%d\n",
                    puVar4_vaddr, rc);
        } else if (env->regs[14] == 0x001194ac) {
            /*
             * FUN_001192e0's own job-submission kick -- confirmed via
             * full disassembly (not just the decompile) of
             * 0x001192e0-0x001194bc. At this exact instruction, `r5`
             * holds `iVar1`, the CCB control struct loaded once at
             * `0x00119380: ldr r5,[r11,#0x40]` and never reloaded --
             * from which:
             *   - `[r5+0x8]`  = ring base (array of 0x20-byte command
             *     slots)
             *   - `[r5+0xc]`  = *pointer to* the write-offset counter
             *     (dereferenced twice in the real wait loop at
             *     0x001193ac: `**(iVar1+0xc)` is the current write
             *     offset)
             *   - `[r5+0x10]` = *pointer to* the read-offset counter,
             *     advanced only by the real EDM as it actually
             *     consumes commands -- we don't model the EDM doing
             *     any work at all, so without this, the write-offset
             *     counter would advance on every submitted job while
             *     the read-offset counter never moves: after 256
             *     submissions the ring looks permanently full
             *     (`(write+1)&0xff == read`), and every job past that
             *     point would stall for ~10 (virtual) seconds in
             *     pvrsrvd's own retry loop before failing with error 9
             *     -- a real, eventual deadlock, not a cosmetic gap.
             * By the time of this kick, pvrsrvd has already advanced
             * the write counter itself (confirmed at 0x00119484, a few
             * instructions earlier in the same function) -- so
             * "instantly processing" the job we just saw, the same
             * way milestone 2 instantly acks the boot/reset handshake,
             * means catching the read counter up to equal the write
             * counter: the slot is freed, and the ring can never look
             * full as a result of our own non-consumption.
             */
            uint32_t ccb = env->regs[5];
            uint32_t write_ptr_addr, write_val, read_ptr_addr;

            if (cpu_memory_rw_debug(current_cpu, ccb + 0xc,
                                    (uint8_t *) &write_ptr_addr, 4, false) == 0 &&
                cpu_memory_rw_debug(current_cpu, write_ptr_addr,
                                    (uint8_t *) &write_val, 4, false) == 0 &&
                cpu_memory_rw_debug(current_cpu, ccb + 0x10,
                                    (uint8_t *) &read_ptr_addr, 4, false) == 0) {
                uint32_t sp = env->regs[13];
                uint32_t cmd_type = 0xffffffff;

                cpu_memory_rw_debug(current_cpu, read_ptr_addr,
                                    (uint8_t *) &write_val, 4, true);

                /*
                 * The original command-type argument (`param_2` in the
                 * decompile -- FUN_001192e0's own second parameter) is
                 * stored once at function entry at `[sp+0xc]`
                 * (`0x001192ec: str r1,[sp,#0xc]`) and only ever read
                 * afterward (confirmed by scanning the full function
                 * body for any other write to that stack slot -- there
                 * is none), so it's reliably recoverable here
                 * regardless of which of `FUN_001192e0`'s several
                 * callers -- `FUN_00118afc`'s power-transition path
                 * (type 3), `FUN_001194c0`'s various job submitters
                 * (types 0/1/4/5/8 -- the real TA kick, 3D kick, and at
                 * least two distinct "flush and wait on a host-memory
                 * flag" operations, each confirmed via decompiling
                 * every one of `FUN_001194c0`'s six real callers), or
                 * `FUN_001192e0`'s own recursive self-call (type 6, an
                 * internal priority bump) -- led to this exact kick
                 * instruction, which is otherwise shared code for all
                 * of them.
                 */
                cpu_memory_rw_debug(current_cpu, sp + 0xc,
                                    (uint8_t *) &cmd_type, 4, false);

                fprintf(stderr, "SGX_DEBUG: CCB job kick -- cmd_type=%u, "
                        "instantly \"processed\", read-ptr @0x%08x caught "
                        "up to write-ptr value %u\n",
                        cmd_type, read_ptr_addr, write_val);

                /*
                 * Type 4 (`FUN_00119568`, decompiled in full): the ONLY
                 * one of the six real `FUN_001194c0` callers confirmed
                 * to synchronously poll a *host-memory* completion flag
                 * after submitting, rather than just firing-and-
                 * forgetting into the ring -- `FUN_0010edd0(iVar1+8, 1,
                 * 1, 100, 10000)`, i.e. "wait for bit 0 of *(iVar1+8) to
                 * be 1", where `iVar1 = **(iVar2+0x7c8)` -- the exact
                 * same double-pointer structure (and the exact same
                 * expression, `*(int*)(param_1+0xa0)` for `iVar2`) as
                 * `FUN_001186ec`'s own boot/reset-ack flag, just a
                 * different byte offset within it (+8 here vs. +0
                 * there) -- so this is almost certainly one shared
                 * "device status block", with distinct bits/fields for
                 * distinct operations. Derived fresh via `r11` (which
                 * is this exact `iVar2` inside `FUN_001192e0` --
                 * confirmed via disassembly: `ldr r5,[r11,#0x40]` is
                 * the CCB struct lookup used above) rather than cached
                 * from the boot kick, so this doesn't depend on ever
                 * having seen that kick first.
                 *
                 * Type 5 (`FUN_001176b8`, the only one of
                 * `FUN_001194c0`'s six callers that passes cmd_type 5 --
                 * confirmed both by checking every other call site and
                 * by `FUN_001176b8` itself having exactly one caller,
                 * `FUN_00117a84`'s case 1, so this is the *only* path
                 * that can produce `cmd_type==5` here): ALSO
                 * synchronously polls a host-memory flag afterward
                 * (`if ((*puVar4 & 1) != 0) break;`), but `puVar4`
                 * (`*(param_1+0x54)` dereferenced in `FUN_001176b8`,
                 * held in its own `r5` for the rest of the function,
                 * confirmed via disassembly) comes from a different
                 * object than the one `r11` points to here, with no
                 * live register carrying it down into this frame --
                 * unlike type 4, it has to be recovered from the
                 * stack. `FUN_001176b8` calls `FUN_001194c0` directly
                 * (`bl 0x001194c0` at `0x00117724`), which pushes
                 * `{r4,r5,r6,r7,r8,r10,lr}` (7 regs, saving the
                 * caller's live r5 -- our `puVar4` -- at
                 * `[its_own_sp+0x10]`) before its own `sub sp,sp,#0xc`;
                 * `FUN_001194c0` then calls `FUN_001192e0` directly
                 * too (`bl 0x001192e0` at `0x00119518`, sp unchanged by
                 * `bl` itself), which pushes `{r4..r11,lr}` (9 regs)
                 * before its own `sub sp,sp,#0x34`. Composing these two
                 * fixed frame sizes gives `FUN_001194c0`'s own sp, at
                 * the moment it made that call, as `(this function's
                 * current sp) + 0x24 + 0x34 = +0x58`; `puVar4` was
                 * saved at `+0x10` from *that* -- so `puVar4 =
                 * *(sp+0x68)` here, valid only because `cmd_type==5`
                 * uniquely identifies this exact call chain having been
                 * the one that reached this kick.
                 *
                 * Every other recognized type (0, 1, 3, 6, 8) is
                 * understood only at the "submits into the ring, gets
                 * instantly drained" level established above -- their
                 * own completion signaling (sync-object counters for
                 * the TA/3D kicks, types 0 and 1; etc.) is NOT yet
                 * modeled, logged here rather than silently assumed
                 * correct.
                 */
                if (cmd_type == 4) {
                    uint32_t flags_base_ptr, flags_base, ack;

                    if (cpu_memory_rw_debug(current_cpu, env->regs[11] + 0x7c8,
                                            (uint8_t *) &flags_base_ptr, 4, false) == 0 &&
                        cpu_memory_rw_debug(current_cpu, flags_base_ptr,
                                            (uint8_t *) &flags_base, 4, false) == 0) {
                        ack = 1;
                        cpu_memory_rw_debug(current_cpu, flags_base + 8,
                                            (uint8_t *) &ack, 4, true);
                        fprintf(stderr, "SGX_DEBUG: CCB job kick -- cmd_type=4, "
                                "wrote completion flag to 0x%08x\n",
                                flags_base + 8);
                    }
                } else if (cmd_type == 5) {
                    uint32_t puVar4_addr, ack;

                    if (cpu_memory_rw_debug(current_cpu, sp + 0x68,
                                            (uint8_t *) &puVar4_addr, 4, false) == 0) {
                        /*
                         * This command is GETMISCINFO's compat handshake:
                         * FUN_0011779c (pvrsrvd's finalise callback, called
                         * from INITSRV_DISCONNECT) zeroes the reply block
                         * (FUN_001176b8 clears P+4..P+0x5b) and, once bit 0
                         * of P[0] is set, requires the "uKernel" to have
                         * filled in:
                         *   P+0x0c == 0x10610  (DDK 1.6.16)
                         *   P+0x10 == 0xf89    (build 3977)
                         *   P+0x18 == 0
                         *   P+0x1c == 0x6001c  (== devinfo+0x94)
                         *   P+0x28..P+0x58 == devinfo+0x98..devinfo+0xc8
                         *     (the struct-size table pvrsrvinit.so passed
                         *     in; 13 words)
                         * Otherwise it returns 0x19/0x1a, pvrsrvd's
                         * "init server" SUCCESSFUL flag stays false, and
                         * every normal client's first bridge message
                         * (CONNECT_SERVICES) is rejected -- so no EGL
                         * client can ever eglInitialize. r11 is devinfo
                         * here (same object as the +0x7c8 host-control
                         * lookup above).
                         */
                        uint32_t devinfo = env->regs[11];
                        uint32_t w[13], opts = 0, i;

                        if (cpu_memory_rw_debug(current_cpu, devinfo + 0x94,
                                                (uint8_t *) &opts, 4, false) == 0 &&
                            cpu_memory_rw_debug(current_cpu, devinfo + 0x98,
                                                (uint8_t *) w, sizeof(w), false) == 0) {
                            uint32_t v;

                            v = 0x10610;
                            cpu_memory_rw_debug(current_cpu, puVar4_addr + 0x0c,
                                                (uint8_t *) &v, 4, true);
                            v = 0xf89;
                            cpu_memory_rw_debug(current_cpu, puVar4_addr + 0x10,
                                                (uint8_t *) &v, 4, true);
                            v = 0;
                            cpu_memory_rw_debug(current_cpu, puVar4_addr + 0x18,
                                                (uint8_t *) &v, 4, true);
                            v = 0x6001c;
                            cpu_memory_rw_debug(current_cpu, puVar4_addr + 0x1c,
                                                (uint8_t *) &v, 4, true);
                            for (i = 0; i < 13; i++) {
                                cpu_memory_rw_debug(current_cpu,
                                                    puVar4_addr + 0x28 + i * 4,
                                                    (uint8_t *) &w[i], 4, true);
                            }
                            fprintf(stderr, "SGX_DEBUG: GETMISCINFO compat "
                                    "reply filled in at 0x%08x (devinfo=0x%08x, "
                                    "devinfo+0x94=0x%08x%s)\n",
                                    puVar4_addr, devinfo, opts,
                                    opts == 0x6001c ? "" : " -- UNEXPECTED, "
                                    "expected 0x6001c");
                        } else {
                            fprintf(stderr, "SGX_DEBUG: GETMISCINFO compat "
                                    "reply NOT filled in -- could not read "
                                    "devinfo (r11=0x%08x)\n", devinfo);
                        }

                        ack = 1;
                        cpu_memory_rw_debug(current_cpu, puVar4_addr,
                                            (uint8_t *) &ack, 4, true);
                        fprintf(stderr, "SGX_DEBUG: CCB job kick -- cmd_type=5, "
                                "wrote completion flag to 0x%08x\n",
                                puVar4_addr);
                    }
                } else if (cmd_type == 0) {
                    /*
                     * TA/3D DoKick (bridge 0x52 -> FUN_001197b0).
                     * FUN_001192e0 saved its param_3 -- the kick struct
                     * b -- at [sp+8] (read-only afterwards). Offsets
                     * from b: +0x208 (only if [+0x204] != 0), +0x20c,
                     * +0x210, count [+0x1f0] (<=4) of syncs at
                     * +0x1f4+4i, and, if [+0x1e8] != 0, [+0x24] syncs
                     * through the array at [+0x2c].
                     */
                    uint32_t b, v, n, arr, i;

                    if (sgx_rd32(sp + 0x8, &b) == 0 && b) {
                        {   /* uKernel writebacks: TA pairs b+0x30/0x38, 3D pairs b+0x34/0x1b8 */
                            uint32_t cnt, dv, val, k;
                            if (sgx_rd32(b + 0x30, &cnt) == 0) {
                                cnt = cnt > 0x20 ? 0x20 : cnt;
                                for (k = 0; k < cnt; k++) {
                                    if (sgx_rd32(b + 0x38 + 0xc * k, &dv) == 0 &&
                                        sgx_rd32(b + 0x3c + 0xc * k, &val) == 0) {
                                        sgx_writeback(opaque, "TA", dv, val);
                                    }
                                }
                            }
                            if (sgx_rd32(b + 0x34, &cnt) == 0) {
                                cnt = cnt > 0x20 ? 0x20 : cnt;
                                for (k = 0; k < cnt; k++) {
                                    if (sgx_rd32(b + 0x1b8 + 0xc * k, &dv) == 0 &&
                                        sgx_rd32(b + 0x1bc + 0xc * k, &val) == 0) {
                                        sgx_writeback(opaque, "3D", dv, val);
                                    }
                                }
                            }
                        }
                        if (sgx_rd32(b + 0x204, &v) == 0 && v &&
                            sgx_rd32(b + 0x208, &v) == 0) {
                            sgx_sync_done(v);
                        }
                        if (sgx_rd32(b + 0x20c, &v) == 0) {
                            sgx_sync_done(v);
                        }
                        if (sgx_rd32(b + 0x210, &v) == 0) {
                            sgx_sync_done(v);
                        }
                        if (sgx_rd32(b + 0x1f0, &n) == 0) {
                            n = n > 4 ? 4 : n;
                            for (i = 0; i < n; i++) {
                                if (sgx_rd32(b + 0x1f4 + 4 * i, &v) == 0) {
                                    sgx_sync_done(v);
                                }
                            }
                        }
                        if (sgx_rd32(b + 0x1e8, &v) == 0 && v &&
                            sgx_rd32(b + 0x24, &n) == 0 && n &&
                            sgx_rd32(b + 0x2c, &arr) == 0 && arr) {
                            n = n > 64 ? 64 : n;
                            for (i = 0; i < n; i++) {
                                if (sgx_rd32(arr + 4 * i, &v) == 0) {
                                    sgx_sync_done(v);
                                }
                            }
                        }
                        fprintf(stderr, "SGX_DEBUG: CCB job kick -- cmd_type=0 "
                                "(TA/3D), marked syncs of kick struct "
                                "0x%08x complete\n", b);
                    }
                } else if (cmd_type == 1) {
                    /*
                     * SUBMITTRANSFER (bridge 0x5c -> FUN_00119ae4, the
                     * pvr2d blit path). FUN_00119ae4 keeps its param_2
                     * (b1) in r4 the whole time; FUN_001194c0 pushed it
                     * at its own sp+0xc = kick sp+0x58+0xc = sp+0x64.
                     * b1[3], b1[4]: write syncs; unless b1[0x11]&2:
                     * b1[5] src syncs at b1[6+i], b1[0xb] dst syncs at
                     * b1[0xc+i] (both counts < 6).
                     */
                    uint32_t b1, v, n, flags, i;

                    if (sgx_rd32(sp + 0x64, &b1) == 0 && b1) {
                        {   /* uKernel-side writeback pairs {devVA, value} of the transfer cmd */
                            uint32_t M = 0, base = 0, off2 = 0, cn = 0, k;
                            if (sgx_rd32(b1, &M) == 0 && M && sgx_rd32(M, &base) == 0 &&
                                sgx_rd32(b1 + 4, &off2) == 0 &&
                                sgx_rd32(base + off2 + 4 * 0x22, &cn) == 0 && cn >= 1 && cn <= 4) {
                                for (k = 0; k < cn; k++) {
                                    uint32_t dv = 0, val = 0, pa = 0, old = 0;
                                    int rc;
                                    sgx_rd32(base + off2 + 4 * (0x23 + 2 * k), &dv);
                                    sgx_rd32(base + off2 + 4 * (0x24 + 2 * k), &val);
                                    rc = dv ? sgx_mmu_walk(opaque, dv, &pa) : -9;
                                    if (rc == 0) {
                                        address_space_read(&address_space_memory, pa,
                                                           MEMTXATTRS_UNSPECIFIED, &old, 4);
                                        address_space_write(&address_space_memory, pa,
                                                            MEMTXATTRS_UNSPECIFIED, &val, 4);
                                    }
                                    SGX_TRACE("SGX_DEBUG:   xfer writeback #%u devVA=0x%08x "
                                              "value=%u walk rc=%d pa=0x%08x old=%u\n",
                                              k, dv, val, rc, pa, old);
                                }
                            }
                        }
                        if (sgx_rd32(b1 + 0x0c, &v) == 0) {
                            sgx_sync_done(v);
                        }
                        if (sgx_rd32(b1 + 0x10, &v) == 0) {
                            sgx_sync_done(v);
                        }
                        if (sgx_rd32(b1 + 0x44, &flags) == 0 &&
                            !(flags & 2)) {
                            if (sgx_rd32(b1 + 0x14, &n) == 0) {
                                n = n > 5 ? 5 : n;
                                for (i = 0; i < n; i++) {
                                    if (sgx_rd32(b1 + 0x18 + 4 * i, &v) == 0) {
                                        sgx_sync_done(v);
                                    }
                                }
                            }
                            if (sgx_rd32(b1 + 0x2c, &n) == 0) {
                                n = n > 5 ? 5 : n;
                                for (i = 0; i < n; i++) {
                                    if (sgx_rd32(b1 + 0x30 + 4 * i, &v) == 0) {
                                        sgx_sync_done(v);
                                    }
                                }
                            }
                        }
                        fprintf(stderr, "SGX_DEBUG: CCB job kick -- cmd_type=1 "
                                "(transfer), marked syncs of kick struct "
                                "0x%08x complete\n", b1);
                    }
                } else if (cmd_type == 6) {
                    /*
                     * Internal priority-bump kick: the driver waits
                     * (result ignored, ~1 s of virtual time otherwise)
                     * for bit 0 of hostctl[3] (H+0xc), H = *(devinfo+
                     * 0x7cc). Ack it.
                     */
                    uint32_t H, f;

                    if (sgx_rd32(env->regs[11] + 0x7cc, &H) == 0 && H &&
                        sgx_rd32(H + 0xc, &f) == 0) {
                        sgx_wr32(H + 0xc, f | 1);
                        fprintf(stderr, "SGX_DEBUG: CCB job kick -- "
                                "cmd_type=6, acked H+0xc\n");
                    }
                } else {
                    fprintf(stderr, "SGX_DEBUG: CCB job kick -- cmd_type=%u "
                            "has no completion-flag handling yet (ring "
                            "bookkeeping only)\n", cmd_type);
                }

                /*
                 * Real hardware signals job completion asynchronously
                 * via the "SGX ISR" interrupt pvrsrvd registers at
                 * bring-up (QNX's InterruptAttachEvent -- confirmed
                 * via the `InterruptAttachEvent` string present in the
                 * binary; no separate decompilable ISR function exists
                 * because QNX delivers this as a plain wake-up event
                 * to a waiting thread, not a callback run in interrupt
                 * context). Pulse rather than hold the line: nothing
                 * here models EUR_CR_EVENT_STATUS/HOST_CLEAR as an
                 * actual pending-bit register (both always read 0, see
                 * file comment), so there is no "cause" register for a
                 * held-high line to wait on being cleared.
                 */
                /*
                 * TA (0) / 3D (1) kicks: raise the SW_EVENT bit (0x4000)
                 * the way the real uKernel does when a job finishes, so
                 * pvrsrvd's ISR (FUN_00118344: status[0x12c] &
                 * enable[0x130] & 0x4000, then HOST_CLEAR[0x134] <-
                 * 0x80004000) sees a real cause, clears it, and runs the
                 * MISR (which wakes clients blocked in
                 * PVRSRV_BRIDGE_EVENT_OBJECT_WAIT, e.g. HMI). Note the
                 * register naming in the header comment above is swapped
                 * relative to this: 0x12c is EVENT_STATUS and 0x130 is
                 * EVENT_HOST_ENABLE (the driver writes 0x4000 into 0x130
                 * at init and reads it back). Other command types are
                 * deliberately left alone for now.
                 */
                if (cmd_type == 0 || cmd_type == 1) {
                    s->regs[EUR_CR_EVENT_ACTIVE_MASK / 4] |= 0x4000;
                }
                qemu_irq_pulse(s->irq);
            } else {
                fprintf(stderr, "SGX_DEBUG: CCB job kick -- failed to "
                        "resolve ring pointers via r5=0x%08x\n", ccb);
            }
        }
    }

    /* EVENT_HOST_CLEAR: write-1-to-clear against EVENT_STATUS (0x12c). */
    if (aligned == EUR_CR_EVENT_HOST_CLEAR) {
        s->regs[EUR_CR_EVENT_ACTIVE_MASK / 4] &= ~v;
    }

    s->regs[aligned / 4] = v;
}

static const MemoryRegionOps omap3_sgx_ops = {
    .read = omap3_sgx_read,
    .write = omap3_sgx_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid = {
        /* real hardware: "limited to 32-bit data accesses" (TRM 11.4) */
        .min_access_size = 4,
        .max_access_size = 4,
    },
};

static void omap3_sgx_reset(DeviceState *dev)
{
    Omap3SgxState *s = OMAP3_SGX(dev);

    memset(s->regs, 0, sizeof(s->regs));
}

static void omap3_sgx_realize(DeviceState *dev, Error **errp)
{
    Omap3SgxState *s = OMAP3_SGX(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    sysbus_init_irq(sbd, &s->irq);
    memory_region_init_io(&s->iomem, OBJECT(dev), &omap3_sgx_ops, s,
                          "omap3-sgx", OMAP3_SGX_REGION_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
}

static void omap3_sgx_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = omap3_sgx_realize;
    device_class_set_legacy_reset(dc, omap3_sgx_reset);
    dc->user_creatable = false;
}

static const TypeInfo omap3_sgx_info = {
    .name          = TYPE_OMAP3_SGX,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Omap3SgxState),
    .class_init    = omap3_sgx_class_init,
};

static void omap3_sgx_register_types(void)
{
    type_register_static(&omap3_sgx_info);
}

type_init(omap3_sgx_register_types)
