/*
 * Copyright (c) 2013-2017, Alex Taradov <alex@taradov.com>, Ha Thach for
 * Adafruit <info@adafruit.com>
 * All rights reserved.
 *
 * This is mostly a re-mix of Alex Taradovs excellent Free-DAP code - we just
 * put both halves into one library and wrapped it up in Arduino compatibility
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include "Adafruit_DAP.h"
#include "dap.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "Arduino.h"

//--------------------------------------------------------------------+
// MACRO TYPEDEF CONSTANT ENUM DECLARATION
//--------------------------------------------------------------------+
#define DHCSR 0xe000edf0
#define DEMCR 0xe000edfc
#define AIRCR 0xe000ed0c

#define DAP_DBGMCU_IDCODE 0xE0042000
#define STM32_FLASHSIZE 0x1FFF7A22

// Flash Interface Registers
#define FLASH_R_BASE 0x40023C00UL
#define FLASH_ACR (FLASH_R_BASE + 0x00)
#define FLASH_KEYR (FLASH_R_BASE + 0x04)
#define FLASH_OPTKEYR (FLASH_R_BASE + 0x08)
#define FLASH_SR (FLASH_R_BASE + 0x0C)
#define FLASH_CR (FLASH_R_BASE + 0x10)
#define FLASH_OPTCR (FLASH_R_BASE + 0x14)
#define FLASH_OPTCR1 (FLASH_R_BASE + 0x18)

/*******************  Bits definition for FLASH_SR register  ******************/
#define FLASH_SR_EOP_Pos (0U)
#define FLASH_SR_EOP_Msk (0x1UL << FLASH_SR_EOP_Pos) /*!< 0x00000001 */
#define FLASH_SR_EOP FLASH_SR_EOP_Msk
#define FLASH_SR_SOP_Pos (1U)
#define FLASH_SR_SOP_Msk (0x1UL << FLASH_SR_SOP_Pos) /*!< 0x00000002 */
#define FLASH_SR_SOP FLASH_SR_SOP_Msk
#define FLASH_SR_WRPERR_Pos (4U)
#define FLASH_SR_WRPERR_Msk (0x1UL << FLASH_SR_WRPERR_Pos) /*!< 0x00000010 */
#define FLASH_SR_WRPERR FLASH_SR_WRPERR_Msk
#define FLASH_SR_PGAERR_Pos (5U)
#define FLASH_SR_PGAERR_Msk (0x1UL << FLASH_SR_PGAERR_Pos) /*!< 0x00000020 */
#define FLASH_SR_PGAERR FLASH_SR_PGAERR_Msk
#define FLASH_SR_PGPERR_Pos (6U)
#define FLASH_SR_PGPERR_Msk (0x1UL << FLASH_SR_PGPERR_Pos) /*!< 0x00000040 */
#define FLASH_SR_PGPERR FLASH_SR_PGPERR_Msk
#define FLASH_SR_PGSERR_Pos (7U)
#define FLASH_SR_PGSERR_Msk (0x1UL << FLASH_SR_PGSERR_Pos) /*!< 0x00000080 */
#define FLASH_SR_PGSERR FLASH_SR_PGSERR_Msk
#define FLASH_SR_BSY_Pos (16U)
#define FLASH_SR_BSY_Msk (0x1UL << FLASH_SR_BSY_Pos) /*!< 0x00010000 */
#define FLASH_SR_BSY FLASH_SR_BSY_Msk

/*******************  Bits definition for FLASH_CR register  ******************/
#define FLASH_CR_PG_Pos (0U)
#define FLASH_CR_PG_Msk (0x1UL << FLASH_CR_PG_Pos) /*!< 0x00000001 */
#define FLASH_CR_PG FLASH_CR_PG_Msk
#define FLASH_CR_SER_Pos (1U)
#define FLASH_CR_SER_Msk (0x1UL << FLASH_CR_SER_Pos) /*!< 0x00000002 */
#define FLASH_CR_SER FLASH_CR_SER_Msk
#define FLASH_CR_MER_Pos (2U)
#define FLASH_CR_MER_Msk (0x1UL << FLASH_CR_MER_Pos) /*!< 0x00000004 */
#define FLASH_CR_MER FLASH_CR_MER_Msk
#define FLASH_CR_SNB_Pos (3U)
#define FLASH_CR_SNB_Msk (0x1FUL << FLASH_CR_SNB_Pos) /*!< 0x000000F8 */
#define FLASH_CR_SNB FLASH_CR_SNB_Msk
#define FLASH_CR_SNB_0 (0x01UL << FLASH_CR_SNB_Pos) /*!< 0x00000008 */
#define FLASH_CR_SNB_1 (0x02UL << FLASH_CR_SNB_Pos) /*!< 0x00000010 */
#define FLASH_CR_SNB_2 (0x04UL << FLASH_CR_SNB_Pos) /*!< 0x00000020 */
#define FLASH_CR_SNB_3 (0x08UL << FLASH_CR_SNB_Pos) /*!< 0x00000040 */
#define FLASH_CR_SNB_4 (0x10UL << FLASH_CR_SNB_Pos) /*!< 0x00000080 */
#define FLASH_CR_PSIZE_Pos (8U)
#define FLASH_CR_PSIZE_Msk (0x3UL << FLASH_CR_PSIZE_Pos) /*!< 0x00000300 */
#define FLASH_CR_PSIZE FLASH_CR_PSIZE_Msk
#define FLASH_CR_PSIZE_0 (0x1UL << FLASH_CR_PSIZE_Pos) /*!< 0x00000100 */
#define FLASH_CR_PSIZE_1 (0x2UL << FLASH_CR_PSIZE_Pos) /*!< 0x00000200 */
#define FLASH_CR_STRT_Pos (16U)
#define FLASH_CR_STRT_Msk (0x1UL << FLASH_CR_STRT_Pos) /*!< 0x00010000 */
#define FLASH_CR_STRT FLASH_CR_STRT_Msk
#define FLASH_CR_EOPIE_Pos (24U)
#define FLASH_CR_EOPIE_Msk (0x1UL << FLASH_CR_EOPIE_Pos) /*!< 0x01000000 */
#define FLASH_CR_EOPIE FLASH_CR_EOPIE_Msk
#define FLASH_CR_LOCK_Pos (31U)
#define FLASH_CR_LOCK_Msk (0x1UL << FLASH_CR_LOCK_Pos) /*!< 0x80000000 */
#define FLASH_CR_LOCK FLASH_CR_LOCK_Msk

#define FLASH_CR_PSIZE_WORD (2UL << FLASH_CR_PSIZE_Pos)
// Look up table for MCU ID
struct {
  uint32_t mcuid;
  const char *name;
} _stm32_devices[] = {
    {0x413, "STM32F405xx/07xx and STM32F415xx/17xx"},
    {0x419, "STM32F42xxx and STM32F43xxx"},
    {0x421, "STM32F446 and STM32F469/479"},
    {0x431, "STM32F411xC/E"},
    {0x441, "STM32F412"},
};

enum {
  STM32_DEVICES_COUNT = sizeof(_stm32_devices) / sizeof(_stm32_devices[0])
};

// Flash Layout Organization
// STM32 auto map 0x00 to FLASH_START_ADDR
#define FLASH_START_ADDR 0x08000000

// Nivalo: how long the flash controller may stay busy. A mass erase takes up
// to 16 s and a 128 KB sector up to 2 s with 32-bit parallelism.
#define FLASH_BUSY_TIMEOUT_MS 40000UL

// Nivalo: the largest flash in the sector map below (two 1 MB banks).
#define STM32_MAX_FLASH_KB 2048UL

// Nivalo: DHCSR status bits (C_DEBUGEN; S_HALT; S_RESET_ST, the core was
// reset since DHCSR was last read), and how long deselect() waits for a reset.
#define DHCSR_C_DEBUGEN (1UL << 0)
#define DHCSR_S_HALT (1UL << 17)
#define DHCSR_S_RESET_ST (1UL << 25)
#define RESET_WAIT_MS 100UL

//--------------------------------------------------------------------+
// Implementation
//--------------------------------------------------------------------+

Adafruit_DAP_STM32::Adafruit_DAP_STM32(void)
    : _selected_generation(0xFFFFFFFFUL), _owner_generation(0xFFFFFFFFUL) {
  memset(&target_device, 0, sizeof(target_device));
}

bool Adafruit_DAP_STM32::select(uint32_t *found_id) {
  uint32_t flash_word = 0, mcuid = 0;

  // Nivalo: nothing from an earlier select survives a failed one, and this
  // select() supersedes every earlier one, by any programmer object: this
  // object alone now owns the target for deselect().
  target_device.name = NULL;
  target_device.flash_size = 0;
  *found_id = 0;
  _owner_generation = ++_port_generation;

  if (!dap_target_prepare())
    return false;

  // Stop the core
  if (!dap_write_word(DHCSR, 0xa05f0003) ||
      !dap_write_word(DEMCR, 0x00000001) ||
      !dap_write_word(AIRCR, 0x05fa0004))
    return false;

  // Nivalo: the flash size (KB) is the upper half-word of the aligned word
  // that holds it; a blank or zero value is refused, since erase ranges are
  // checked against it.
  if (!dap_read_word(STM32_FLASHSIZE & ~3UL, &flash_word) ||
      !dap_read_word(DAP_DBGMCU_IDCODE, &mcuid))
    return false;

  if ((flash_word >> 16) == 0 || (flash_word >> 16) > STM32_MAX_FLASH_KB)
    return dap_error("STM32 reports an invalid flash size (%lu KB)",
                     (unsigned long)(flash_word >> 16));

  *found_id = mcuid = (mcuid & 0xFFFUL);
  for (int i = 0; i < STM32_DEVICES_COUNT; i++) {
    if (mcuid == _stm32_devices[i].mcuid) {
      target_device.name = _stm32_devices[i].name;
      break;
    }
  }

  if (target_device.name == NULL)
    return dap_error("unknown STM32 device 0x%03lx", (unsigned long)mcuid);

  // Nivalo: only a recognised device gets a flash size, which every erase and
  // write needs, and only for this connection.
  target_device.flash_size = (flash_word >> 16) * 1024;
  _selected_generation = _owner_generation;

  return true;
}

bool Adafruit_DAP_STM32::flash_unlock(void) {
  uint32_t cr;

  // Nivalo: the key sequence on an unlocked controller locks it until the next
  // reset, so a retry after a failure that left it unlocked writes no keys.
  if (!dap_read_word(FLASH_CR, &cr))
    return false;
  if (!(cr & FLASH_CR_LOCK))
    return true;

  if (!dap_write_word(FLASH_KEYR, 0x45670123) || // key 1
      !dap_write_word(FLASH_KEYR, 0xCDEF89AB) || // key 2
      !dap_read_word(FLASH_CR, &cr))
    return false;
  if (cr & FLASH_CR_LOCK)
    return dap_error("STM32 flash controller stayed locked");

  return true;
}

bool Adafruit_DAP_STM32::flash_lock(void) {
  return dap_write_word(FLASH_CR, FLASH_CR_LOCK);
}

// Nivalo: false when the status can't be read or the controller stays busy.
// Between polls it sleeps a tick, so a high-priority caller doesn't starve the
// idle task (and its watchdog) through an erase.
bool Adafruit_DAP_STM32::flash_wait_idle(void) {
  uint32_t const start = millis();

  for (;;) {
    uint32_t sr;

    if (!dap_read_word(FLASH_SR, &sr))
      return false;
    if (!(sr & FLASH_SR_BSY))
      return true;
    if (millis() - start >= FLASH_BUSY_TIMEOUT_MS)
      return dap_error("STM32 flash still busy after %lu ms",
                       (unsigned long)FLASH_BUSY_TIMEOUT_MS);

    delay(1);
  }
}

void Adafruit_DAP_STM32::erase(void) {
  // Nivalo: like every other flash operation, only after a successful select().
  if (!selected()) {
    dap_error("STM32 mass erase needs a select() after the last connect");
    return;
  }

  // Mass erase with FLASH_VOLTAGE_RANGE_3 (32-bit operation)
  // Set MER bit ( and MER1 if STM32F42xxx and STM32F43xxx)
  // Set STRT bit
  // Mass erase take ~8-9 seconds
  (void)(flash_unlock() && flash_wait_idle() &&
         dap_write_word(FLASH_CR,
                        FLASH_CR_MER | FLASH_CR_STRT | FLASH_CR_PSIZE_WORD) &&
         flash_wait_idle() && flash_lock());
}

uint32_t Adafruit_DAP_STM32::program_start(uint32_t addr, uint32_t size) {
  if (addr >= FLASH_START_ADDR) {
    addr -= FLASH_START_ADDR;
  }

  (void)erase_sectors(addr, size);

  return addr;
}

bool Adafruit_DAP_STM32::programPrepare(uint32_t addr, uint32_t size) {
  if (addr >= FLASH_START_ADDR) {
    addr -= FLASH_START_ADDR;
  }

  return erase_sectors(addr, size);
}

bool Adafruit_DAP_STM32::erase_sectors(uint32_t addr, uint32_t size) {
  // in unit of KBs
  const uint32_t flash_sectors[] = {
      // Bank 0 : sector 0-3 : 16 KB, sector 4: 64 KB, sector 5-11: 128 KB
      16, 16, 16, 16, 64, 128, 128, 128, 128, 128, 128, 128,

      // Bank 1 : sector 0-3 : 16 KB, sector 4: 64 KB, sector 5-11: 128 KB
      16, 16, 16, 16, 64, 128, 128, 128, 128, 128, 128, 128,

      0};

  const uint32_t sector_count =
      sizeof(flash_sectors) / sizeof(flash_sectors[0]);

  uint32_t sec_start = 0;
  uint32_t sec_end = 0;
  uint32_t tempaddr = 0;
  bool covered = false;
  uint64_t const end = (uint64_t)addr + size;

  // Nivalo: an empty range erases nothing (upstream looped over every sector
  // number), and a range past the flash select() found is refused.
  if (size == 0)
    return true;
  if (!selected())
    return dap_error("STM32 erase needs a select() after the last connect");
  if (end > target_device.flash_size)
    return dap_error("erase range 0x%08lx+%lu is outside the %lu byte flash",
                     (unsigned long)addr, (unsigned long)size,
                     (unsigned long)target_device.flash_size);

  for (uint32_t i = 0; i < sector_count; i++) {
    if (tempaddr <= addr) {
      sec_start = i;
    }

    if (end <= tempaddr) {
      sec_end = i - 1;
      covered = true;
      break;
    }

    tempaddr += flash_sectors[i] * 1024;
  }

  if (!covered)
    return dap_error("erase range 0x%08lx+%lu is outside the sector map",
                     (unsigned long)addr, (unsigned long)size);

  if (!flash_unlock())
    return false;

  for (uint32_t i = sec_start; i <= sec_end; i++) {
    if (!flash_wait_idle())
      return false;

    // Set SER, Sector Number, and PSize and Start bit
    if (!dap_write_word(FLASH_CR, FLASH_CR_SER | FLASH_CR_STRT |
                                      (i << FLASH_CR_SNB_Pos) |
                                      FLASH_CR_PSIZE_WORD))
      return false;
  }

  return flash_wait_idle() && flash_lock();
}

void Adafruit_DAP_STM32::programBlock(uint32_t addr, const uint8_t *buf,
                                      uint32_t size) {
  (void)flash_write(addr, buf, size);
}

// Nivalo: false at the first failure; error_message says what failed.
bool Adafruit_DAP_STM32::flash_write(uint32_t addr, const uint8_t *buf,
                                     uint32_t size) {
  uint32_t const whole = size & ~3UL;
  uint8_t tail[4];

  if (!size) {
    return true;
  }

  // Nivalo: an address below the flash is an offset into it, as
  // program_start() takes and returns.
  if (addr < FLASH_START_ADDR) {
    addr += FLASH_START_ADDR;
  }

  // Nivalo: the arguments are checked before the controller is unlocked, so a
  // refused call leaves it as it was.
  if (!selected())
    return dap_error("STM32 flash write needs a select() after the last "
                     "connect");
  if ((addr & 3) || addr < FLASH_START_ADDR ||
      (uint64_t)(addr - FLASH_START_ADDR) + size > target_device.flash_size)
    return dap_error("flash write of %lu bytes at 0x%08lx is unaligned or "
                     "outside the %lu byte flash",
                     (unsigned long)size, (unsigned long)addr,
                     (unsigned long)target_device.flash_size);

  // Nivalo: a final partial word is written whole, padded with 0xff (the value
  // of erased flash), instead of being dropped.
  memset(tail, 0xff, sizeof(tail));
  memcpy(tail, buf + whole, size - whole);

  return flash_unlock() && flash_wait_idle() &&
         // Enable programming bit: PG
         dap_write_word(FLASH_CR, FLASH_CR_PG | FLASH_CR_PSIZE_WORD) &&
         // Program the whole buffer
         (whole == 0 || dap_write_block(addr, buf, (int)whole)) &&
         (whole == size || dap_write_block(addr + whole, tail, 4)) &&
         flash_wait_idle() && flash_lock();
}

bool Adafruit_DAP_STM32::verifyFlash(uint32_t addr, const uint8_t *data,
                                     uint32_t size) {
  uint8_t buf[4 * 1024];

  // Nivalo: an offset into the flash, as programFlash() takes it.
  if (addr < FLASH_START_ADDR) {
    addr += FLASH_START_ADDR;
  }

  while (size) {
    uint32_t const count = min(size, (uint32_t) sizeof(buf));

    // Nivalo: a failed read is a failed verification, whatever buf holds.
    if (!dap_read_block(addr, buf, (int)count)) {
      return false;
    }

    if (memcmp(data, buf, count)) {
      return dap_error("STM32 flash differs from the image near 0x%08lx",
                       (unsigned long)addr);
    }

    data += count;
    addr += count;
    size -= count;
  }

  return true;
}

bool Adafruit_DAP_STM32::programFlash(uint32_t addr, const uint8_t *buf, uint32_t count, bool do_verify) {
  if (!flash_write(addr, buf, count)) {
    return false;
  }

  if (do_verify) {
    return verifyFlash(addr, buf, count);
  }

  return true;
}

void Adafruit_DAP_STM32::deselect(void) {
  uint32_t dhcsr = 0;
  bool caught = false;
  bool cleared = false;
  bool reset_seen = false;
  bool confirmed = false;

  // Nivalo: the selection ends here. Only the programmer whose select() is the
  // latest one since the shared SWD port was connected touches the target (a
  // failed select() too, so it can still release the core it halted).
  target_device.name = NULL;
  target_device.flash_size = 0;
  if (_owner_generation != _port_generation) {
    dap_error("deselect() skipped: the SWD port was connected or another "
              "select() ran since this one");
    return;
  }

  // Each step is tried even after an earlier one failed, and a sticky error
  // from a failed transfer is cleared first. A failed step tells the error
  // handler, which may connect the port or select() the target again, with
  // this programmer or another one. This cleanup belongs to the port
  // generation it started in: any later connect or select() supersedes it, so
  // that's checked again before every access to the target, and the cleanup
  // stops (and says so) once it has moved on.
  uint32_t const generation = _port_generation;
  auto const owned = [generation]() {
    return _port_generation == generation;
  };

  dap_write_reg(SWD_DP_W_ABORT, 0x0000001e);
  if (owned())
    flash_lock();

  // The target is reset with its reset vector caught, so the core stops at
  // the vector of the image now in flash, and it's released only once that
  // reset (DHCSR.S_RESET_ST) and halt are seen. The reset is asked for only
  // after a successful write arms the vector catch and a successful DHCSR
  // read clears S_RESET_ST, so an earlier reset can't count (each gets one
  // retry after an ABORT). Unconfirmed, the core isn't released: it stays
  // halted where it stopped or at the new reset vector, never resuming where
  // it stopped on the new flash contents.
  for (int attempt = 0; attempt < 2 && !caught && owned(); attempt++) {
    caught = dap_write_word(DEMCR, 0x00000001);
    if (!caught && owned())
      dap_write_reg(SWD_DP_W_ABORT, 0x0000001e);
  }
  for (int attempt = 0; attempt < 2 && caught && !cleared && owned();
       attempt++) {
    cleared = dap_read_word(DHCSR, &dhcsr);
    if (!cleared && owned())
      dap_write_reg(SWD_DP_W_ABORT, 0x0000001e);
  }

  if (caught && cleared && owned()) {
    dap_write_word(AIRCR, 0x05fa0004);

    uint32_t const start = millis();
    do {
      delay(1);
      if (!owned())
        break;
      dap_write_reg(SWD_DP_W_ABORT, 0x0000001e);
      if (!owned() || !dap_read_word(DHCSR, &dhcsr))
        continue;
      if (dhcsr & DHCSR_S_RESET_ST)
        reset_seen = true;
      // Halted at the reset vector, or with halting debug off running from it.
      if (reset_seen &&
          ((dhcsr & DHCSR_S_HALT) || !(dhcsr & DHCSR_C_DEBUGEN))) {
        confirmed = true;
        break;
      }
    } while (millis() - start < RESET_WAIT_MS);
  }

  if (confirmed && owned()) {
    dap_write_word(DEMCR, 0x00000000);
    if (owned())
      dap_write_word(DHCSR, 0xa05f0000);
  }

  if (!owned())
    dap_error("deselect() stopped: the SWD port was connected or select() ran "
              "again during it");
  else if (!confirmed)
    dap_error("STM32 reset not confirmed; the core isn't released");
}

bool Adafruit_DAP_STM32::protectBoot(void) {
  return true;
}

bool Adafruit_DAP_STM32::unprotectBoot(void) {
  return true;
}
