// The Adafruit DAP fork's STM32 driver (third_party/adafruit-dap-nivalo, #31) against a fake debugger:
// dap_process_request answers the CMSIS-DAP commands from a model of an STM32F4's debug port, memory
// access port and flash controller, and can fail any word transfer. A failed or short read, a register
// error or a flash controller that stays busy must come back as a false result, never as bytes the
// target didn't send, and the error handler returns. Built with AddressSanitizer where the compiler has
// it, so a copy past the debugger's reply buffer fails the run.
#include <cstdio>
#include <functional>
#include <string>
#include <type_traits>
#include <vector>

#include "Adafruit_DAP.h"
#include "dap.h"

namespace
{
int failures = 0;

void check(bool condition, const std::string &what)
{
    if (condition) return;
    std::printf("FAIL %s\n", what.c_str());
    failures++;
}

const uint32_t FlashBase = 0x08000000U;
const uint32_t FlashBytes = 512U * 1024U; // an STM32F446RE
const uint32_t FlashKeyr = 0x40023C04U;
const uint32_t FlashSr = 0x40023C0CU;
const uint32_t FlashCr = 0x40023C10U;
const uint32_t DbgmcuIdcode = 0xE0042000U;
const uint32_t FlashSizeWord = 0x1FFF7A20U; // the flash size is its upper half-word
const uint32_t Aircr = 0xE000ED0CU;
const uint32_t Dhcsr = 0xE000EDF0U;
const uint32_t Demcr = 0xE000EDFCU;
const uint32_t SramBase = 0x20000000U;
const uint32_t SramBytes = 1024U;
const uint32_t CrPg = 1U << 0, CrSer = 1U << 1, CrMer = 1U << 2, CrStrt = 1U << 16, CrLock = 1U << 31;
const uint32_t SrBsy = 1U << 16;
const int AckNone = 7; // no target drove the ACK bits

struct Access
{
    bool ap;
    bool read;
    uint8_t reg;  // A2|A3
    uint32_t tar; // the address a DRW access is about to use
    uint32_t data;
};

struct Target
{
    std::vector<uint32_t> flash = std::vector<uint32_t>(FlashBytes / 4U, 0xFFFFFFFFU);
    std::vector<uint32_t> sram = std::vector<uint32_t>(SramBytes / 4U, 0U);
    uint32_t flashSizeKb = FlashBytes / 1024U; // the flash size register
    uint32_t idcode = 0x10006421U;             // DBGMCU_IDCODE: an STM32F446
    int resets = 0;                            // system resets (AIRCR.SYSRESETREQ)
    uint32_t tar = 0U;
    bool sticky = false;   // a FAULT holds the AP until the ABORT write clears it (STKERRCLR)
    bool wdataErr = false; // so does a write data parity error (WDERRCLR)
    // The core's halting debug (ARMv7-M): DHCSR.C_DEBUGEN and C_HALT, DEMCR.VC_CORERESET. A local reset
    // keeps C_DEBUGEN and the vector catch and clears C_HALT; the core comes out of it halted only if debug
    // is on and the reset vector is caught. DHCSR.S_RESET_ST reads 1 once after a reset.
    bool debugEnabled = false;
    bool haltRequested = false;
    bool resetVectorCatch = false;
    bool coreHalted = false;
    bool resetSinceRead = false;
    bool flashChangedSinceReset = false;
    bool ranStaleState = false; // the core resumed where it stopped after the flash changed under it
    bool locked = true;    // FLASH_CR.LOCK
    bool lockedUp = false; // keys written to an unlocked controller: FLASH_CR is locked until reset
    int keyStep = 0;
    bool programming = false; // FLASH_CR.PG
    int busyPolls = 0;        // status reads that still show BSY
    bool stuckBusy = false;
    bool linkDown = false;
    int crWrites = 0;
    long accesses = 0; // every DP and AP word transfer
    bool oversizeReply = false;
    bool unalignedAccess = false; // a word access at an address that isn't word aligned
    // Faults
    std::function<bool(const Access &)> fault; // true answers that word transfer with FAULT
    bool shortBlockReply = false;              // a block read reports one word fewer, with an OK status
    bool blockStatusFault = false;             // a block read reports every word, with a FAULT status
    bool writeDataFaults = false;              // a faulted write is a write data parity error
    bool resetIgnored = false;                 // the reset request is acknowledged but nothing resets
    bool badEcho = false;                      // the next reply echoes another command
};

Target target;
std::vector<std::string> reported;

std::function<void()> errorHook; // runs once, from inside the next error report

void onDapError(const char *text)
{
    reported.push_back(text != NULL ? text : "");
    if (errorHook)
    {
        std::function<void()> const hook = errorHook;
        errorHook = nullptr;
        hook();
    }
}

void reset()
{
    target = Target();
    reported.clear();
    errorHook = nullptr;
    nivaloFakeMillis() = 0U;
}

uint32_t get32(const uint8_t *in)
{
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
}

void put32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

uint8_t flashByte(uint32_t offset) { return (uint8_t)(target.flash[offset / 4U] >> (8U * (offset % 4U))); }

void eraseRange(uint32_t offset, uint32_t bytes)
{
    for (uint32_t at = offset; at < offset + bytes; at += 4U) target.flash[at / 4U] = 0xFFFFFFFFU;
    target.flashChangedSinceReset = true;
}

void eraseSector(uint32_t sector)
{
    static const uint32_t kilobytes[] = {16U, 16U, 16U, 16U, 64U, 128U, 128U, 128U};
    if (sector >= sizeof(kilobytes) / sizeof(kilobytes[0])) return;
    uint32_t start = 0U;
    for (uint32_t index = 0U; index < sector; index++) start += kilobytes[index] * 1024U;
    eraseRange(start, kilobytes[sector] * 1024U);
}

uint32_t memRead(uint32_t address)
{
    if (address >= FlashBase && address < FlashBase + FlashBytes) return target.flash[(address - FlashBase) / 4U];
    if (address >= SramBase && address < SramBase + SramBytes) return target.sram[(address - SramBase) / 4U];
    if (address == FlashSizeWord) return (target.flashSizeKb << 16) | 0xFFFFU;
    if (address == DbgmcuIdcode) return target.idcode;
    if (address == FlashSr)
    {
        if (target.stuckBusy) return SrBsy;
        if (target.busyPolls > 0)
        {
            target.busyPolls--;
            return SrBsy;
        }
        return 0U;
    }
    if (address == FlashCr) return (target.locked ? CrLock : 0U) | (target.programming ? CrPg : 0U);
    if (address == Dhcsr)
    {
        uint32_t const value = (target.debugEnabled ? 1U : 0U) | (target.haltRequested ? 2U : 0U) |
                               (target.coreHalted ? 1U << 17 : 0U) | (target.resetSinceRead ? 1U << 25 : 0U);
        target.resetSinceRead = false;
        return value;
    }
    return 0U;
}

bool memWrite(uint32_t address, uint32_t data)
{
    if (address == FlashKeyr)
    {
        static const uint32_t keys[] = {0x45670123U, 0xCDEF89ABU};
        if (!target.locked || target.lockedUp || data != keys[target.keyStep])
        {
            target.lockedUp = true;
            return false;
        }
        if (++target.keyStep == 2)
        {
            target.keyStep = 0;
            target.locked = false;
        }
        return true;
    }
    if (address == FlashCr)
    {
        target.crWrites++;
        if (target.locked || target.lockedUp) return true; // a locked FLASH_CR ignores writes
        if (data & CrLock)
        {
            target.locked = true;
            target.programming = false;
            return true;
        }
        target.programming = (data & CrPg) != 0U;
        if (data & CrStrt)
        {
            if (data & CrMer) eraseRange(0U, FlashBytes);
            else if (data & CrSer) eraseSector((data >> 3) & 0x1FU);
            target.busyPolls = 3;
        }
        return true;
    }
    if (address >= FlashBase && address < FlashBase + FlashBytes)
    {
        if (target.locked || !target.programming || (address & 3U)) return false;
        target.flash[(address - FlashBase) / 4U] &= data; // programming only clears bits
        target.busyPolls = 1;
        target.flashChangedSinceReset = true;
        return true;
    }
    if (address >= SramBase && address < SramBase + SramBytes)
    {
        target.sram[(address - SramBase) / 4U] = data;
        return true;
    }
    if (address == Dhcsr && (data >> 16) == 0xA05FU)
    {
        bool const wasHalted = target.coreHalted;
        target.debugEnabled = (data & 1U) != 0U;
        target.haltRequested = target.debugEnabled && (data & 2U) != 0U;
        target.coreHalted = target.haltRequested;
        if (wasHalted && !target.coreHalted && target.flashChangedSinceReset) target.ranStaleState = true;
        return true;
    }
    if (address == Demcr)
    {
        target.resetVectorCatch = (data & 1U) != 0U;
        return true;
    }
    if (address == Aircr && data == 0x05FA0004U)
    {
        if (target.resetIgnored) return true;
        // A system reset puts the flash controller back to its reset state; the flash keeps its contents.
        target.resets++;
        target.locked = true;
        target.lockedUp = false;
        target.keyStep = 0;
        target.programming = false;
        target.busyPolls = 0;
        target.haltRequested = false;
        target.coreHalted = target.debugEnabled && target.resetVectorCatch;
        target.resetSinceRead = true;
        target.flashChangedSinceReset = false;
        return true;
    }
    return true; // the core's other debug registers
}

int access(uint8_t request, uint32_t &data)
{
    Access attempt;
    attempt.ap = (request & DAP_TRANSFER_APnDP) != 0;
    attempt.read = (request & DAP_TRANSFER_RnW) != 0;
    attempt.reg = (uint8_t)(request & (DAP_TRANSFER_A2 | DAP_TRANSFER_A3));
    attempt.tar = target.tar;
    attempt.data = data;

    target.accesses++;
    if (target.linkDown) return AckNone;
    if (target.fault && target.fault(attempt))
    {
        if (target.writeDataFaults && !attempt.read) target.wdataErr = true;
        else target.sticky = true;
        return DAP_TRANSFER_FAULT;
    }
    if (!attempt.ap)
    {
        if (attempt.read) data = attempt.reg == 0x00 ? 0x2BA01477U : (attempt.reg == 0x04 ? 0xF0000000U : 0U);
        else if (attempt.reg == 0x00)
        {
            if (data & 0x04U) target.sticky = false;   // ABORT.STKERRCLR
            if (data & 0x08U) target.wdataErr = false; // ABORT.WDERRCLR
        }
        return DAP_TRANSFER_OK;
    }
    if (target.sticky || target.wdataErr) return DAP_TRANSFER_FAULT;
    if (attempt.reg == 0x04)
    {
        if (attempt.read) data = target.tar;
        else target.tar = data;
        return DAP_TRANSFER_OK;
    }
    if (attempt.reg == 0x0C)
    {
        uint32_t const at = target.tar;
        target.tar = (at & ~0x3FFU) | ((at + 4U) & 0x3FFU); // auto-increment wraps inside 1 KB
        // The Cortex-M AHB-AP ignores the low address bits of a word access, so an unaligned address reads
        // or writes the aligned word around it. The driver never asks for one.
        if (at & 3U) target.unalignedAccess = true;
        if (attempt.read) data = memRead(at & ~3U);
        else if (!memWrite(at & ~3U, data))
        {
            target.sticky = true;
            return DAP_TRANSFER_FAULT;
        }
    }
    return DAP_TRANSFER_OK;
}
} // namespace

bool dap_init(int, int, int) { return true; }
void dap_setup_clock(int) {}

void dap_process_request(uint8_t *req, uint8_t *resp)
{
    memset(resp, 0, 64);
    resp[0] = req[0];
    if (target.badEcho)
    {
        target.badEcho = false;
        resp[0] = (uint8_t)(req[0] + 1U);
        return;
    }
    switch (req[0])
    {
    case ID_DAP_CONNECT:
        resp[1] = DAP_PORT_SWD;
        break;
    case ID_DAP_DISCONNECT:
    case ID_DAP_TRANSFER_CONFIGURE:
    case ID_DAP_SWD_CONFIGURE:
    case ID_DAP_SWJ_CLOCK:
    case ID_DAP_SWJ_SEQUENCE:
        resp[1] = DAP_OK;
        break;
    case ID_DAP_TRANSFER:
    {
        int const count = req[2];
        const uint8_t *in = &req[3];
        uint8_t *out = &resp[3];
        int done = 0;
        int ack = DAP_TRANSFER_OK;
        for (; done < count; done++)
        {
            uint8_t const request = *in++;
            uint32_t data = 0U;
            if (!(request & DAP_TRANSFER_RnW))
            {
                data = get32(in);
                in += 4;
            }
            ack = access(request, data);
            if (ack != DAP_TRANSFER_OK) break;
            if (request & DAP_TRANSFER_RnW)
            {
                put32(out, data);
                out += 4;
            }
        }
        resp[1] = (uint8_t)done;
        resp[2] = (uint8_t)ack;
        break;
    }
    case ID_DAP_TRANSFER_BLOCK:
    {
        int const count = req[2] | (req[3] << 8);
        uint8_t const request = req[4];
        bool const read = (request & DAP_TRANSFER_RnW) != 0;
        const uint8_t *in = &req[5];
        uint8_t *out = &resp[4];
        int done = 0;
        int ack = DAP_TRANSFER_OK;
        if (read && 4 + 4 * count > 64)
        {
            target.oversizeReply = true; // the real debugger would write past its report
            resp[3] = DAP_TRANSFER_ERROR;
            break;
        }
        for (; done < count; done++)
        {
            uint32_t data = read ? 0U : get32(in);
            if (!read) in += 4;
            ack = access(request, data);
            if (ack != DAP_TRANSFER_OK) break;
            if (read)
            {
                put32(out, data);
                out += 4;
            }
        }
        if (target.shortBlockReply && read && done > 0) done--;
        if (target.blockStatusFault && read) ack = DAP_TRANSFER_FAULT;
        resp[1] = (uint8_t)done;
        resp[2] = (uint8_t)(done >> 8);
        resp[3] = (uint8_t)ack;
        break;
    }
    default:
        resp[0] = 0xFF;
        break;
    }
}

namespace
{
// A pattern with no erased (0xff) byte, so a dropped or unread byte shows.
uint8_t patternByte(uint32_t index, uint32_t seed) { return (uint8_t)(((index * 31U + seed) % 254U) + 1U); }

void fillFlash(uint32_t seed)
{
    for (uint32_t word = 0U; word < FlashBytes / 4U; word++)
    {
        uint32_t value = 0U;
        for (uint32_t byte = 0U; byte < 4U; byte++) value |= (uint32_t)patternByte(word * 4U + byte, seed) << (8U * byte);
        target.flash[word] = value;
    }
}

bool connected(Adafruit_DAP_STM32 &dap)
{
    uint32_t id = 0U;
    return dap.begin(1, 2, 3, onDapError) && dap.targetConnect() && dap.select(&id);
}

void readsExactlyTheBytesAsked()
{
    reset();
    fillFlash(7U);
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "read: connects");
    const uint32_t offsets[] = {0U, 4U, 0x3F8U, 0x7FCU};
    const int sizes[] = {1, 2, 3, 4, 5, 10, 23, 24, 25, 27, 100, 1021, 1024, 1030, 4102};
    for (uint32_t offset : offsets)
        for (int size : sizes)
        {
            std::vector<uint8_t> buffer((size_t)size + 8U, 0xAAU);
            std::string what = "read " + std::to_string(size) + " at +" + std::to_string(offset);
            check(dap.dap_read_block(FlashBase + offset, buffer.data(), size), what + ": succeeds");
            bool same = true;
            for (int index = 0; index < size; index++)
                if (buffer[(size_t)index] != flashByte(offset + (uint32_t)index)) same = false;
            check(same, what + ": the target's bytes, a final partial word included");
            bool untouched = true;
            for (size_t index = (size_t)size; index < buffer.size(); index++)
                if (buffer[index] != 0xAAU) untouched = false;
            check(untouched, what + ": nothing written past the buffer");
        }
    check(!target.oversizeReply, "read: every reply fits a report");
    check(!target.unalignedAccess, "read: every word access is aligned");
    check(reported.empty(), "read: no error reported");
}

void aFailedOrShortReadIsAFailure()
{
    Adafruit_DAP_STM32 dap;
    uint8_t buffer[64] = {0};

    reset();
    fillFlash(3U);
    check(connected(dap), "faulted read: connects");
    target.fault = [](const Access &a) { return a.ap && a.read && a.reg == 0x0C && a.tar == FlashBase + 8U; };
    check(!dap.dap_read_block(FlashBase, buffer, 24), "a block read whose third word faults fails");
    check(!reported.empty(), "the faulted read is reported, and the handler returned");

    reset();
    check(connected(dap), "short reply: connects");
    target.shortBlockReply = true;
    check(!dap.dap_read_block(FlashBase, buffer, 24), "a block read with one word fewer than asked fails");

    reset();
    check(connected(dap), "status: connects");
    target.blockStatusFault = true;
    check(!dap.dap_read_block(FlashBase, buffer, 24), "a block read with a failed status fails, all words counted");

    reset();
    check(connected(dap), "bad echo: connects");
    target.badEcho = true;
    check(!dap.dap_read_block(FlashBase, buffer, 8), "a reply to another command fails the read");

    reset();
    check(connected(dap), "address write: connects");
    target.fault = [](const Access &a) { return a.ap && !a.read && a.reg == 0x04; };
    check(!dap.dap_read_block(FlashBase, buffer, 8), "a failed address write fails the read");

    reset();
    check(connected(dap), "block write: connects");
    target.fault = [](const Access &a) { return a.ap && !a.read && a.reg == 0x0C && a.tar == 0x20000008U; };
    check(!dap.dap_write_block(0x20000000U, buffer, 24), "a block write whose third word faults fails");

    reset();
    check(connected(dap), "unaligned: connects");
    check(!dap.dap_read_block(FlashBase + 2U, buffer, 8), "an unaligned block read is refused");
    check(!dap.dap_write_block(FlashBase + 2U, buffer, 8), "an unaligned block write is refused");

    reset();
    check(connected(dap), "register: connects");
    target.fault = [](const Access &a) { return a.ap && a.read && a.reg == 0x0C; };
    uint32_t value = 0x12345678U;
    check(!dap.dap_read_word(DbgmcuIdcode, &value), "a faulted register read fails");
    check(dap.dap_read_word(DbgmcuIdcode) == 0U, "the one-argument register read returns 0 on a failure");
}

void verifyFailsWhenTheReadFails()
{
    reset();
    for (uint32_t word = 0U; word < 256U; word++) target.flash[word] = 0U;
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "verify: connects");
    const std::vector<uint8_t> zeros(1024U, 0U);
    check(dap.verifyFlash(FlashBase, zeros.data(), (uint32_t)zeros.size()), "verify: matching flash verifies");
    target.fault = [](const Access &a) { return a.ap && a.read && a.reg == 0x0C && a.tar >= FlashBase + 512U; };
    check(!dap.verifyFlash(FlashBase, zeros.data(), (uint32_t)zeros.size()),
          "verify fails when a read fails, even where the reply's zeros would match");
}

void connectAndSelectNeedATarget()
{
    reset();
    target.linkDown = true;
    Adafruit_DAP_STM32 dap;
    check(dap.begin(1, 2, 3, onDapError), "select: begins");
    check(!dap.targetConnect(), "no target: connect fails");
    target.linkDown = false;
    check(dap.targetConnect(), "a target: connect succeeds");

    uint32_t id = 0U;
    check(dap.select(&id), "select succeeds");
    check(id == 0x421U && dap.target_device.name != NULL && dap.target_device.flash_size == FlashBytes,
          "select reports the device and its flash size");
    check(!target.unalignedAccess, "select reads the flash size with an aligned word access");

    target.fault = [](const Access &a) { return a.ap && a.read && a.reg == 0x0C && a.tar == DbgmcuIdcode; };
    check(!dap.select(&id), "select fails when the device id can't be read");
    check(id == 0U && dap.target_device.name == NULL && dap.target_device.flash_size == 0U,
          "a failed select leaves nothing from the earlier one");
}

std::vector<uint8_t> imageOf(size_t length, uint32_t seed)
{
    std::vector<uint8_t> image(length);
    for (size_t index = 0U; index < length; index++) image[index] = patternByte((uint32_t)index, seed);
    return image;
}

bool flashHolds(const std::vector<uint8_t> &image)
{
    for (size_t index = 0U; index < image.size(); index++)
        if (flashByte((uint32_t)index) != image[index]) return false;
    for (size_t index = image.size(); index % 4U != 0U; index++)
        if (flashByte((uint32_t)index) != 0xFFU) return false;
    return true;
}

void programsAnOddLengthImage()
{
    reset();
    fillFlash(9U); // the old image
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "program: connects");
    const std::vector<uint8_t> image = imageOf(3U * 504U + 6U, 1U);
    check(dap.programPrepare(FlashBase, (uint32_t)image.size()), "program: the sectors erase");
    check(dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), true), "program: writes and verifies");
    check(flashHolds(image), "program: the flash holds the image, its final partial word padded with 0xff");
    check(target.locked && !target.lockedUp, "program: the flash is locked again");
    check(!target.unalignedAccess, "program: every word access is aligned");
    int const resets = target.resets;
    dap.deselect();
    check(target.resets == resets + 1 && !target.coreHalted && !target.debugEnabled && !target.ranStaleState,
          "program: deselect starts the new image from its reset, never from where the core stopped");
    check(reported.empty(), "program: no error reported");
}

void programmingErrorsAreReturned()
{
    const std::vector<uint8_t> image = imageOf(1000U, 2U);
    Adafruit_DAP_STM32 dap;

    reset();
    check(connected(dap) && dap.programPrepare(FlashBase, (uint32_t)image.size()), "PG fault: prepares");
    target.fault = [](const Access &a) { return a.ap && !a.read && a.reg == 0x0C && a.tar == FlashCr && (a.data & CrPg); };
    check(!dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), false),
          "a failed control register write fails programming");
    check(!reported.empty(), "the failed register write is reported, and the handler returned");

    reset();
    check(connected(dap) && dap.programPrepare(FlashBase, (uint32_t)image.size()), "word fault: prepares");
    target.fault = [](const Access &a) { return a.ap && !a.read && a.reg == 0x0C && a.tar == FlashBase + 600U; };
    check(!dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), false),
          "a word that fails to program fails programming");

    reset();
    check(connected(dap) && dap.programPrepare(FlashBase, (uint32_t)image.size()), "lock fault: prepares");
    target.fault = [](const Access &a) { return a.ap && !a.read && a.reg == 0x0C && a.tar == FlashCr && (a.data & CrLock); };
    check(!dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), false),
          "a failed lock after the write fails programming");

    reset();
    check(connected(dap), "erase fault: connects");
    target.fault = [](const Access &a) { return a.ap && !a.read && a.reg == 0x0C && a.tar == FlashCr && (a.data & CrSer); };
    check(!dap.programPrepare(FlashBase, (uint32_t)image.size()), "a failed sector erase fails the preparation");
}

void aFlashThatStaysBusyTimesOut()
{
    reset();
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "busy: connects");
    target.stuckBusy = true;
    check(!dap.programPrepare(FlashBase, 4096U), "a flash that stays busy fails the preparation");
    check(nivaloFakeMillis() >= 40000U && nivaloFakeMillis() < 41000U, "it gives up after 40 s");
    const std::vector<uint8_t> image = imageOf(64U, 4U);
    check(!dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), false),
          "programming a flash that stays busy fails");
    dap.erase(); // returns
}

void recoversAfterAFailedProgramming()
{
    reset();
    fillFlash(5U);
    Adafruit_DAP_STM32 dap;
    const std::vector<uint8_t> candidate = imageOf(2048U, 6U);
    check(connected(dap) && dap.programPrepare(FlashBase, (uint32_t)candidate.size()), "recovery: prepares");
    bool once = true;
    target.fault = [&once](const Access &a) {
        bool const hit = once && a.ap && !a.read && a.reg == 0x0C && a.tar == FlashBase + 1024U;
        if (hit) once = false;
        return hit;
    };
    check(!dap.programFlash(FlashBase, candidate.data(), (uint32_t)candidate.size(), true),
          "recovery: the candidate fails mid-write");
    check(!target.locked, "recovery: the failure left the flash controller unlocked");

    // What the handler does next: connect again (select() resets the target, which locks the flash
    // controller) and write the known-good image.
    const std::vector<uint8_t> knownGood = imageOf(1501U, 8U);
    uint32_t id = 0U;
    int const resets = target.resets;
    check(dap.targetConnect() && dap.select(&id), "recovery: reconnects");
    check(target.resets == resets + 1 && target.locked, "recovery: the reset locked the flash controller");
    check(dap.programPrepare(FlashBase, (uint32_t)knownGood.size()), "recovery: erases again");
    check(dap.programFlash(FlashBase, knownGood.data(), (uint32_t)knownGood.size(), true),
          "recovery: the known-good image writes and verifies");
    check(flashHolds(knownGood) && !target.lockedUp, "recovery: the flash holds the known-good image");
}

void retriesWithoutAReset()
{
    reset();
    fillFlash(5U);
    Adafruit_DAP_STM32 dap;
    const std::vector<uint8_t> candidate = imageOf(2048U, 6U);
    check(connected(dap) && dap.programPrepare(FlashBase, (uint32_t)candidate.size()), "retry: prepares");
    bool once = true;
    target.fault = [&once](const Access &a) {
        bool const hit = once && a.ap && !a.read && a.reg == 0x0C && a.tar == FlashBase + 1024U;
        if (hit) once = false;
        return hit;
    };
    check(!dap.programFlash(FlashBase, candidate.data(), (uint32_t)candidate.size(), true), "retry: the write fails");

    // Clearing the sticky error without a reset leaves the flash controller unlocked: no keys may go to it.
    int const resets = target.resets;
    check(dap.dap_target_prepare(), "retry: the sticky error clears");
    check(!target.locked, "retry: the flash controller is still unlocked");
    const std::vector<uint8_t> knownGood = imageOf(1501U, 8U);
    check(dap.programPrepare(FlashBase, (uint32_t)knownGood.size()), "retry: erases again without locking up");
    check(dap.programFlash(FlashBase, knownGood.data(), (uint32_t)knownGood.size(), true),
          "retry: the known-good image writes and verifies");
    check(flashHolds(knownGood) && !target.lockedUp && target.resets == resets,
          "retry: the flash holds the known-good image, with no reset");
}

void partialWordsAreNotWrittenToMemory()
{
    reset();
    target.sram[0] = 0x04030201U;
    target.sram[1] = 0x44332211U;
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "memory: connects");
    const uint8_t five[] = {0xA1U, 0xA2U, 0xA3U, 0xA4U, 0xA5U};
    check(!dap.dap_write_block(SramBase, five, 5), "a block write of a partial word is refused");
    check(target.sram[0] == 0x04030201U && target.sram[1] == 0x44332211U, "a refused block write writes nothing");
    check(dap.dap_write_block(SramBase, five, 4) && target.sram[0] == 0xA4A3A2A1U && target.sram[1] == 0x44332211U,
          "a whole-word block write writes exactly its words");
}

void aBlankFlashSizeIsRefused()
{
    const uint32_t blanks[] = {0U, 0xFFFFU};
    for (uint32_t blank : blanks)
    {
        reset();
        fillFlash(11U);
        target.flashSizeKb = blank;
        std::string const what = "flash size " + std::to_string(blank) + ": ";
        Adafruit_DAP_STM32 dap;
        uint32_t id = 0U;
        check(dap.begin(1, 2, 3, onDapError) && dap.targetConnect(), what + "connects");
        check(!dap.select(&id) && dap.target_device.flash_size == 0U, what + "select fails");
        int const writes = target.crWrites;
        check(!dap.programPrepare(FlashBase, FlashBytes + 4U), what + "no erase without a flash size");
        const std::vector<uint8_t> image = imageOf(64U, 3U);
        check(!dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), false),
              what + "no programming without a flash size");
        reported.clear();
        dap.erase();
        check(!reported.empty(), what + "no mass erase without a flash size, and it's reported");
        check(target.crWrites == writes && target.locked && target.flash[0] != 0xFFFFFFFFU,
              what + "the flash controller was never touched");
    }
}

void anUnknownDeviceIsRefused()
{
    reset();
    fillFlash(12U);
    target.idcode = 0x10006423U; // not in the driver's table
    Adafruit_DAP_STM32 dap;
    uint32_t id = 0U;
    check(dap.begin(1, 2, 3, onDapError) && dap.targetConnect(), "unknown: connects");
    check(!dap.select(&id) && id == 0x423U, "unknown: select fails and reports the id");
    check(dap.target_device.name == NULL && dap.target_device.flash_size == 0U, "unknown: no flash size is kept");
    int const writes = target.crWrites;
    const std::vector<uint8_t> image = imageOf(64U, 3U);
    check(!dap.programPrepare(FlashBase, (uint32_t)image.size()), "unknown: nothing is erased");
    check(!dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), true), "unknown: nothing is programmed");
    dap.erase();
    check(target.crWrites == writes && target.flash[0] != 0xFFFFFFFFU, "unknown: the flash controller was never touched");
    int const resets = target.resets;
    dap.deselect();
    check(target.resets == resets + 1 && !target.coreHalted && !target.debugEnabled,
          "unknown: deselect() after the failed select() still releases the core");
}

void offsetsAddressTheFlash()
{
    reset();
    fillFlash(14U);
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "offsets: connects");
    // The upstream flow: program_start() takes an address and returns the offset to program at.
    const std::vector<uint8_t> image = imageOf(1501U, 15U);
    uint32_t const offset = dap.program_start(FlashBase, (uint32_t)image.size());
    check(offset == 0U, "offsets: program_start returns the offset");
    dap.programBlock(offset, image.data(), (uint32_t)image.size());
    check(flashHolds(image), "offsets: programBlock at the offset writes the flash");
    check(dap.verifyFlash(offset, image.data(), (uint32_t)image.size()), "offsets: verifyFlash at the offset verifies");

    const std::vector<uint8_t> next = imageOf(999U, 16U);
    check(dap.programPrepare(0U, (uint32_t)next.size()) &&
              dap.programFlash(0U, next.data(), (uint32_t)next.size(), true),
          "offsets: programPrepare and programFlash take an offset");
    check(flashHolds(next) && !target.unalignedAccess, "offsets: the flash holds the next image");
}

bool refusesFlashWork(Adafruit_DAP_STM32 &dap, const std::string &what)
{
    int const writes = target.crWrites;
    const std::vector<uint8_t> image = imageOf(64U, 3U);
    reported.clear();
    bool const prepared = dap.programPrepare(FlashBase, (uint32_t)image.size());
    bool const programmed = dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), false);
    dap.erase();
    bool const refused = !prepared && !programmed && reported.size() == 3U && target.crWrites == writes;
    check(refused, what + ": no erase, mass erase or programming, each reported");
    return refused;
}

void deselectReleasesTheCore()
{
    const bool writeDataErrors[] = {false, true};
    for (bool writeDataError : writeDataErrors)
    {
        std::string const what = writeDataError ? "deselect after a write data error" : "deselect after a fault";
        reset();
        fillFlash(17U);
        Adafruit_DAP_STM32 dap;
        check(connected(dap) && target.coreHalted, what + ": select halts the core");
        target.writeDataFaults = writeDataError;
        target.fault = [](const Access &a) { return a.ap && a.reg == 0x0C && a.tar == FlashBase; };
        check(!dap.dap_write_word(FlashBase, 0U), what + ": a transfer faults");
        target.fault = nullptr;
        int const resets = target.resets;
        reported.clear();
        dap.deselect();
        check(target.resets == resets + 1 && !target.sticky && !target.wdataErr,
              what + ": the sticky error clears and the target is reset");
        check(reported.empty(), what + ": the error is cleared first, so every step of deselect() succeeds");
        check(!target.coreHalted && !target.debugEnabled, what + ": the core runs its firmware");
        refusesFlashWork(dap, what);
    }
}

void aReconnectNeedsANewSelect()
{
    reset();
    fillFlash(18U);
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "reconnect: connects and selects");
    check(dap.targetConnect(), "reconnect: connects again");
    refusesFlashWork(dap, "reconnect without select");
    uint32_t id = 0U;
    check(dap.select(&id) && dap.programPrepare(FlashBase, 64U), "reconnect: select allows flash work again");
}

void anyConnectEndsEverySelection()
{
    reset();
    fillFlash(22U);
    Adafruit_DAP_STM32 first;
    check(connected(first), "shared port: the first programmer selects");
    Adafruit_DAP_STM32 second; // the same SWD port, another object
    check(second.begin(1, 2, 3, onDapError) && second.targetConnect(), "shared port: a second programmer connects");
    refusesFlashWork(first, "shared port, after another programmer connected");

    reset();
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "low-level connect: selects");
    check(dap.dap_connect(), "low-level connect: connects the port again");
    refusesFlashWork(dap, "low-level connect without select");
}

bool isDhcsrRead(const Access &a) { return a.ap && a.read && a.reg == 0x0C && a.tar == Dhcsr; }
bool isResetRequest(const Access &a) { return a.ap && !a.read && a.reg == 0x0C && a.tar == Aircr; }

// Programs an image, so the core would run stale code if it resumed where it stopped.
void programTarget(Adafruit_DAP_STM32 &dap, const std::string &what)
{
    reset();
    fillFlash(23U);
    const std::vector<uint8_t> image = imageOf(512U, 24U);
    check(connected(dap) && dap.programPrepare(FlashBase, (uint32_t)image.size()) &&
              dap.programFlash(FlashBase, image.data(), (uint32_t)image.size(), true),
          what + ": programs");
    reported.clear();
}

void deselectReleasesOnlyAfterAConfirmedReset()
{
    struct Scenario
    {
        const char *name;
        bool resetHappens;
        bool released;
    };
    // Each scenario's faults, in the order deselect() meets them.
    const Scenario scenarios[] = {
        {"reset request faults", false, false},
        {"reset request ignored", false, false},
        {"every status read faults", false, false},
        {"two status reads and the reset request fault", false, false},
        {"the first status read faults once", true, true},
        {"status reads fault after the reset request", true, false},
    };
    for (int index = 0; index < 6; index++)
    {
        const Scenario &scenario = scenarios[index];
        std::string const what = std::string("deselect, ") + scenario.name;
        Adafruit_DAP_STM32 dap;
        programTarget(dap, what);
        int dhcsrReads = 0;
        bool resetRequested = false;
        switch (index)
        {
        case 0:
            target.fault = isResetRequest;
            break;
        case 1:
            target.resetIgnored = true;
            break;
        case 2:
            target.fault = isDhcsrRead;
            break;
        case 3:
            target.fault = [&dhcsrReads](const Access &a) {
                return isResetRequest(a) || (isDhcsrRead(a) && dhcsrReads++ < 2);
            };
            break;
        case 4:
            target.fault = [&dhcsrReads](const Access &a) { return isDhcsrRead(a) && dhcsrReads++ < 1; };
            break;
        default:
            target.fault = [&resetRequested](const Access &a) {
                if (isResetRequest(a)) resetRequested = true;
                return isDhcsrRead(a) && resetRequested;
            };
            break;
        }
        int const resets = target.resets;
        dap.deselect();
        check(target.resets == resets + (scenario.resetHappens ? 1 : 0), what + ": resets as expected");
        check(!target.ranStaleState, what + ": the core never resumes where it stopped");
        if (scenario.released)
        {
            check(!target.coreHalted && !target.debugEnabled, what + ": the new image runs");
        }
        else
        {
            check(target.coreHalted, what + ": the core stays halted");
            check(!reported.empty(), what + ": it's reported");
        }
        if (index == 1) check(reported.size() == 1U, what + ": the unconfirmed reset is reported");
        target.fault = nullptr;
    }
}

void aFailedVectorCatchWriteAsksForNoReset()
{
    // select() halts the core and then fails at its vector catch write; deselect()'s fails too.
    reset();
    fillFlash(26U);
    Adafruit_DAP_STM32 dap;
    uint32_t id = 0U;
    check(dap.begin(1, 2, 3, onDapError) && dap.targetConnect(), "vector catch: connects");
    target.fault = [](const Access &a) { return a.ap && !a.read && a.reg == 0x0C && a.tar == Demcr; };
    check(!dap.select(&id) && target.coreHalted, "vector catch: select() fails with the core halted");
    int const resets = target.resets;
    reported.clear();
    dap.deselect();
    check(target.resets == resets && target.coreHalted,
          "vector catch: without it no reset is asked for, and the core stays halted");
    check(!reported.empty(), "vector catch: it's reported");
}

void aLaterSelectSupersedesTheOwner()
{
    reset();
    fillFlash(27U);
    Adafruit_DAP_STM32 first;
    check(connected(first), "superseded: the first programmer selects");
    Adafruit_DAP_STM32 second; // on the same connection, without connecting again
    uint32_t id = 0U;
    check(second.select(&id), "superseded: a second programmer selects");
    refusesFlashWork(first, "superseded: the first programmer");
    int const resets = target.resets;
    long const accesses = target.accesses;
    reported.clear();
    first.deselect();
    check(target.accesses == accesses && target.resets == resets && target.coreHalted,
          "superseded: the first programmer's deselect() doesn't touch the target");
    check(!reported.empty(), "superseded: the skipped deselect() is reported");
    check(second.programPrepare(FlashBase, 64U), "superseded: the second programmer keeps its selection");
    second.deselect();
    check(target.resets == resets + 1 && !target.coreHalted, "superseded: the second programmer releases the target");
}

void aHandlerThatSelectsElsewhereStopsTheCleanup()
{
    // The first programmer's deselect() reports a failed vector catch write; its error handler selects the
    // target with a second programmer, which resets and halts it. The first must not go on to reset and
    // release the core the second now owns.
    reset();
    fillFlash(28U);
    Adafruit_DAP_STM32 first;
    check(connected(first), "handler: the first programmer selects");
    Adafruit_DAP_STM32 second;
    bool secondSelected = false;
    bool once = true;
    target.fault = [&once](const Access &a) {
        bool const hit = once && a.ap && !a.read && a.reg == 0x0C && a.tar == Demcr;
        if (hit) once = false;
        return hit;
    };
    errorHook = [&second, &secondSelected]() {
        uint32_t id = 0U;
        secondSelected = second.select(&id);
    };
    int const resets = target.resets;
    reported.clear();
    first.deselect();
    check(secondSelected, "handler: the second programmer selected from inside the error handler");
    check(target.resets == resets + 1 && target.coreHalted,
          "handler: only the second programmer's select() reset the target; the core stays halted");
    check(reported.size() == 2U, "handler: the failed write and the stopped cleanup are reported");
    check(second.programPrepare(FlashBase, 64U), "handler: the second programmer keeps its selection");
    second.deselect();
    check(target.resets == resets + 2 && !target.coreHalted, "handler: the second programmer releases the target");
}

void aHandlerThatSelectsAgainStopsTheCleanup()
{
    // The same programmer selects again from inside the error handler of its own deselect(): the newer
    // select() owns the target, and the older cleanup must not reset and release it.
    reset();
    fillFlash(29U);
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "reselect: selects");
    bool selectedAgain = false;
    bool once = true;
    target.fault = [&once](const Access &a) {
        bool const hit = once && a.ap && !a.read && a.reg == 0x0C && a.tar == Demcr;
        if (hit) once = false;
        return hit;
    };
    errorHook = [&dap, &selectedAgain]() {
        uint32_t id = 0U;
        selectedAgain = dap.select(&id);
    };
    int const resets = target.resets;
    reported.clear();
    dap.deselect();
    check(selectedAgain, "reselect: selected again from inside the error handler");
    check(target.resets == resets + 1 && target.coreHalted,
          "reselect: only the newer select() reset the target; the core stays halted");
    check(reported.size() == 2U, "reselect: the failed write and the stopped cleanup are reported");
    check(dap.programPrepare(FlashBase, 64U) && target.coreHalted, "reselect: the newer selection programs a halted core");
}

void losingTheTargetDuringTheReleaseIsReported()
{
    // The release's vector catch clear fails, and its error handler selects with a second programmer.
    reset();
    fillFlash(30U);
    Adafruit_DAP_STM32 first;
    check(connected(first), "release: the first programmer selects");
    Adafruit_DAP_STM32 second;
    target.fault = [](const Access &a) { return a.ap && !a.read && a.reg == 0x0C && a.tar == Demcr && a.data == 0U; };
    errorHook = [&second]() {
        uint32_t id = 0U;
        (void)second.select(&id);
    };
    int const resets = target.resets;
    reported.clear();
    first.deselect();
    target.fault = nullptr;
    check(target.resets == resets + 2 && target.coreHalted,
          "release: the first reset, then the second programmer's select(); the core stays halted");
    check(reported.size() == 2U, "release: the failed write and the stopped cleanup are reported");
    check(second.programPrepare(FlashBase, 64U), "release: the second programmer keeps its selection");
}

void aStaleProgrammerLeavesTheTargetAlone()
{
    reset();
    fillFlash(25U);
    Adafruit_DAP_STM32 stale;
    check(connected(stale), "stale: the first programmer selects");
    Adafruit_DAP_STM32 current;
    check(connected(current), "stale: a second programmer connects and selects");
    int const resets = target.resets;
    long const accesses = target.accesses;
    reported.clear();
    stale.deselect();
    check(target.accesses == accesses && target.resets == resets && target.coreHalted && target.debugEnabled,
          "stale: its deselect() doesn't touch the target");
    check(!reported.empty(), "stale: the skipped deselect() is reported");
    check(current.programPrepare(FlashBase, 64U), "stale: the current programmer keeps its selection");
    current.deselect();
    check(target.resets == resets + 1 && !target.coreHalted, "stale: the current programmer releases the target");
}

void recoversAfterAWriteDataError()
{
    reset();
    fillFlash(19U);
    Adafruit_DAP_STM32 dap;
    const std::vector<uint8_t> candidate = imageOf(2048U, 20U);
    check(connected(dap) && dap.programPrepare(FlashBase, (uint32_t)candidate.size()), "write data error: prepares");
    target.writeDataFaults = true;
    bool once = true;
    target.fault = [&once](const Access &a) {
        bool const hit = once && a.ap && !a.read && a.reg == 0x0C && a.tar == FlashBase + 1024U;
        if (hit) once = false;
        return hit;
    };
    check(!dap.programFlash(FlashBase, candidate.data(), (uint32_t)candidate.size(), true),
          "write data error: the candidate fails");
    check(target.wdataErr, "write data error: the parity error holds the access port");
    const std::vector<uint8_t> knownGood = imageOf(1501U, 21U);
    uint32_t id = 0U;
    check(dap.targetConnect() && dap.select(&id) && !target.wdataErr, "write data error: reconnects and clears it");
    check(dap.programPrepare(FlashBase, (uint32_t)knownGood.size()) &&
              dap.programFlash(FlashBase, knownGood.data(), (uint32_t)knownGood.size(), true) && flashHolds(knownGood),
          "write data error: the known-good image writes and verifies");
}

void aRefusedWriteLeavesTheControllerLocked()
{
    reset();
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "refused: connects");
    const std::vector<uint8_t> image = imageOf(8U, 2U);
    check(!dap.programFlash(FlashBase + 2U, image.data(), 4U, false), "an unaligned flash write is refused");
    check(!dap.programFlash(FlashBase + FlashBytes - 4U, image.data(), 8U, false),
          "a flash write past the end is refused");
    check(!dap.programFlash(SramBase, image.data(), 4U, false), "a flash write outside the flash is refused");
    check(target.locked && !target.programming && target.crWrites == 0,
          "a refused write leaves the flash controller locked and untouched");
}

void crcReportsAFailedRead()
{
    reset();
    fillFlash(13U);
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "crc: connects");
    Adafruit_DAP_CRC32 expected;
    for (uint32_t offset = 0U; offset < 1000U; offset++)
    {
        uint8_t const byte = flashByte(offset);
        expected.add(&byte, 1U);
    }
    uint32_t crc = 0U;
    check(dap.computeFlashCRC32(FlashBase, 1000U, &crc) && crc == expected.get(), "crc: the checked sum matches");
    target.fault = [](const Access &a) { return a.ap && a.read && a.reg == 0x0C && a.tar >= FlashBase + 512U; };
    check(!dap.computeFlashCRC32(FlashBase, 1000U, &crc), "crc: a failed read fails the checked sum");
    check(dap.computeFlashCRC32(FlashBase, 1000U) == 0U, "crc: the unchecked sum is 0 after a failed read");
}

static_assert(!std::is_copy_constructible<Adafruit_DAP_STM32>::value &&
                  !std::is_copy_assignable<Adafruit_DAP_STM32>::value,
              "a programmer's error_message can point into it, so it can't be copied");

void eraseRangesAreChecked()
{
    reset();
    Adafruit_DAP_STM32 dap;
    check(connected(dap), "ranges: connects");
    int const before = target.crWrites;
    check(dap.programPrepare(FlashBase, 0U), "an empty range prepares");
    check(target.crWrites == before, "an empty range erases nothing");
    check(!dap.programPrepare(FlashBase, FlashBytes + 4U), "a range past the flash is refused");
    check(!dap.programPrepare(FlashBase + FlashBytes - 4U, 8U), "a range running past the flash end is refused");
}
} // namespace

int main()
{
    readsExactlyTheBytesAsked();
    aFailedOrShortReadIsAFailure();
    verifyFailsWhenTheReadFails();
    connectAndSelectNeedATarget();
    programsAnOddLengthImage();
    programmingErrorsAreReturned();
    aFlashThatStaysBusyTimesOut();
    recoversAfterAFailedProgramming();
    retriesWithoutAReset();
    partialWordsAreNotWrittenToMemory();
    aBlankFlashSizeIsRefused();
    anUnknownDeviceIsRefused();
    offsetsAddressTheFlash();
    deselectReleasesTheCore();
    aReconnectNeedsANewSelect();
    anyConnectEndsEverySelection();
    deselectReleasesOnlyAfterAConfirmedReset();
    aStaleProgrammerLeavesTheTargetAlone();
    aFailedVectorCatchWriteAsksForNoReset();
    aLaterSelectSupersedesTheOwner();
    aHandlerThatSelectsElsewhereStopsTheCleanup();
    aHandlerThatSelectsAgainStopsTheCleanup();
    losingTheTargetDuringTheReleaseIsReported();
    recoversAfterAWriteDataError();
    aRefusedWriteLeavesTheControllerLocked();
    crcReportsAFailedRead();
    eraseRangesAreChecked();
    if (failures == 0) std::printf("dap transfer tests passed\n");
    return failures == 0 ? 0 : 1;
}
