// The Adafruit DAP fork's STM32 driver (third_party/adafruit-dap-nivalo, #31) against a fake debugger:
// dap_process_request answers the CMSIS-DAP commands from a model of an STM32F4's debug port, memory
// access port and flash controller, and can fail any word transfer. A failed or short read, a register
// error or a flash controller that stays busy must come back as a false result, never as bytes the
// target didn't send, and the error handler returns. Built with AddressSanitizer where the compiler has
// it, so a copy past the debugger's reply buffer fails the run.
#include <cstdio>
#include <functional>
#include <string>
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
    uint32_t tar = 0U;
    bool sticky = false;   // a FAULT holds the AP until the ABORT write clears it
    bool locked = true;    // FLASH_CR.LOCK
    bool lockedUp = false; // keys written to an unlocked controller: FLASH_CR is locked until reset
    int keyStep = 0;
    bool programming = false; // FLASH_CR.PG
    int busyPolls = 0;        // status reads that still show BSY
    bool stuckBusy = false;
    bool linkDown = false;
    int crWrites = 0;
    bool oversizeReply = false;
    // Faults
    std::function<bool(const Access &)> fault; // true answers that word transfer with FAULT
    bool shortBlockReply = false;              // a block read reports one word fewer, with an OK status
    bool blockStatusFault = false;             // a block read reports every word, with a FAULT status
    bool badEcho = false;                      // the next reply echoes another command
};

Target target;
std::vector<std::string> reported;

void onDapError(const char *text) { reported.push_back(text != NULL ? text : ""); }

void reset()
{
    target = Target();
    reported.clear();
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
    address &= ~3U; // a word access ignores the low address bits
    if (address >= FlashBase && address < FlashBase + FlashBytes) return target.flash[(address - FlashBase) / 4U];
    if (address == FlashSizeWord) return ((FlashBytes / 1024U) << 16) | 0xFFFFU;
    if (address == DbgmcuIdcode) return 0x10006421U;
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
        if (target.locked || target.lockedUp) return false;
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
        return true;
    }
    return true; // the core's debug registers
}

int access(uint8_t request, uint32_t &data)
{
    Access attempt;
    attempt.ap = (request & DAP_TRANSFER_APnDP) != 0;
    attempt.read = (request & DAP_TRANSFER_RnW) != 0;
    attempt.reg = (uint8_t)(request & (DAP_TRANSFER_A2 | DAP_TRANSFER_A3));
    attempt.tar = target.tar;
    attempt.data = data;

    if (target.linkDown) return AckNone;
    if (target.fault && target.fault(attempt))
    {
        target.sticky = true;
        return DAP_TRANSFER_FAULT;
    }
    if (!attempt.ap)
    {
        if (attempt.read) data = attempt.reg == 0x00 ? 0x2BA01477U : (attempt.reg == 0x04 ? 0xF0000000U : 0U);
        else if (attempt.reg == 0x00 && (data & 0x04U)) target.sticky = false; // ABORT.STKERRCLR
        return DAP_TRANSFER_OK;
    }
    if (target.sticky) return DAP_TRANSFER_FAULT;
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
        if (attempt.read) data = memRead(at);
        else if (!memWrite(at, data))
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

    // What the handler does next: connect again and write the known-good image.
    const std::vector<uint8_t> knownGood = imageOf(1501U, 8U);
    uint32_t id = 0U;
    check(dap.targetConnect() && dap.select(&id), "recovery: reconnects");
    check(dap.programPrepare(FlashBase, (uint32_t)knownGood.size()), "recovery: erases again without locking up");
    check(dap.programFlash(FlashBase, knownGood.data(), (uint32_t)knownGood.size(), true),
          "recovery: the known-good image writes and verifies");
    check(flashHolds(knownGood) && !target.lockedUp, "recovery: the flash holds the known-good image");
}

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
    eraseRangesAreChecked();
    if (failures == 0) std::printf("dap transfer tests passed\n");
    return failures == 0 ? 0 : 1;
}
