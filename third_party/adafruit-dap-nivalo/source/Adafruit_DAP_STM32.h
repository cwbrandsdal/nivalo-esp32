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

#ifndef ADAFRUIT_DAP_STM32_H_
#define ADAFRUIT_DAP_STM32_H_

// DAP for STM32
class Adafruit_DAP_STM32 : public Adafruit_DAP {
public:
  Adafruit_DAP_STM32(void);
  ~Adafruit_DAP_STM32(void){};

  //------------- Common API -------------//
  virtual uint32_t getTypeID(void) {
    return DAP_TYPEID_STM32;
  }

  bool select(uint32_t *id);
  void deselect(void);

  void erase(void);
  uint32_t program_start(uint32_t addr, uint32_t size);
  void programBlock(uint32_t addr, const uint8_t *buf, uint32_t size);

  bool protectBoot(void);
  bool unprotectBoot(void);

  bool programFlash(uint32_t addr, const uint8_t *buf, uint32_t count, bool do_verify = true);
  bool verifyFlash(uint32_t addr, const uint8_t *data, uint32_t size);

  // Nivalo: erases the sectors that [addr, addr + size) covers, like
  // program_start(), and returns false on a failure. Erasing and programming
  // need a successful select(), whose flash size bounds them; programFlash()
  // pads an image's final partial word with 0xff. erase(), program_start()
  // and programBlock() keep upstream's signatures: they stop at the first
  // failure, which only error_message reports.
  bool programPrepare(uint32_t addr, uint32_t size);

private:
  // Nivalo: this object's select() is the latest one on the shared SWD port,
  // which no connect (by any programmer object) followed, it succeeded, and no
  // deselect() came after it.
  bool selected(void) const {
    return target_device.flash_size != 0 &&
           _selected_generation == _port_generation;
  }
  uint32_t _selected_generation;
  // Nivalo: the port generation this object's last select() started, failed
  // or not; deselect() touches the target only while it's still current.
  uint32_t _owner_generation;
  bool owns_target(void) const {
    return _owner_generation == _port_generation;
  }

  bool flash_wait_idle(void);
  bool flash_unlock(void);
  bool flash_lock(void);
  bool erase_sectors(uint32_t offset, uint32_t size);
  bool flash_write(uint32_t addr, const uint8_t *buf, uint32_t size);
};

#endif /* ADAFRUIT_DAP_STM32_H_ */
