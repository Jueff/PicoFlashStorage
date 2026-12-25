/*
 * SPDX-FileCopyrightText: 2025-2026 Juergen Winkler <MobaLedLib@gmx.at>
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
*/

#include "SecureSector.h"
#include <cstdlib> // For malloc and free
#include <cstring> // For memcpy and memset
#include <cstdint>
#include "Arduino.h" // For Serial
#include "crc16.h"
#include "PicoFlashStorage.h"

namespace PicoFlashStorage
{

  SecureSector::SecureSector(uint16_t sectorNumber, const uint8_t identity[8])
  {
    buffer = (uint8_t*)malloc(FLASH_PAGE_SIZE);
    memcpy(this->identity, identity, 8);
    eraseCount = 1;
    this->sectorNumber = sectorNumber;
    isValid();
  }

  SecureSector::~SecureSector()
  {
    free(buffer);
  }

  int SecureSector::nextEraseCount(int eraseCount)
  {
    if (eraseCount >= MaxEraseCount) return 0;
    return ++eraseCount;
  }

  bool SecureSector::isHeaderValid() const
  {
    return headerValid;
  }

  int SecureSector::getEraseCount() const
  {
    return eraseCount;
  }

  uint16_t SecureSector::getSectorNumber() const
  {
    return sectorNumber;
  }

  bool SecureSector::isValid()
  {
    uint8_t* address = (uint8_t*)XIP_BASE + sectorNumber * FLASH_SECTOR_SIZE;
    memcpy(buffer, address, FLASH_PAGE_SIZE);
    memcpy(buffer, identity, sizeof(identity));
    setCRC(0, 14);

    headerValid = (memcmp(address, buffer, 16) == 0);
    if (!headerValid)
    {
      PFS_LOG(1, "Header of sector %d is invalid\r\n", sectorNumber);
    }
    eraseCount = (buffer[11] << 16) + (buffer[12] << 8) + (buffer[13]);
    return headerValid;
  }

  bool SecureSector::format(int eraseCount)
  {
    for (uint8_t retry = 0; retry < 3; retry++)
    {
      if (formatOnce(eraseCount)) return true;
    }
    // The sector isn't used until it has been formatted successfully. Keep the intended erase count
    // instead of the one read from the invalid header, otherwise the sort order of the sectors is wrong.
    headerValid = false;
    this->eraseCount = eraseCount;
    return false;
  }

  bool SecureSector::formatOnce(int eraseCount)
  {
    this->eraseCount = eraseCount;
    const uint8_t* address = (const uint8_t*)XIP_BASE + sectorNumber * FLASH_SECTOR_SIZE;
    if (!isEmpty())
    {
      // Invalidate the header first. If power is lost while erasing, a partly erased sector with
      // a valid header would be treated as sector with free space.
      memcpy(buffer, address, FLASH_PAGE_SIZE);
      memset(buffer, 0, 16);
      FlashStorage::beginFlashAccess();
      uint32_t ints = save_and_disable_interrupts();
      flash_range_program(sectorNumber * FLASH_SECTOR_SIZE, buffer, FLASH_PAGE_SIZE);
      restore_interrupts(ints);
      FlashStorage::endFlashAccess();
    }
    memset(buffer, 0xff, FLASH_PAGE_SIZE);
    memcpy(buffer, identity, sizeof(identity));
    buffer[11] = eraseCount >> 16;
    buffer[12] = eraseCount >> 8;
    buffer[13] = eraseCount;
    setCRC(0, 14);
    FlashStorage::beginFlashAccess();
    uint32_t ints = save_and_disable_interrupts();
    flash_range_erase(sectorNumber * FLASH_SECTOR_SIZE, FLASH_SECTOR_SIZE);
    flash_range_program(sectorNumber * FLASH_SECTOR_SIZE, buffer, FLASH_PAGE_SIZE);
    restore_interrupts(ints);
    FlashStorage::endFlashAccess();
    PFS_LOG(3, "formatting sector %d with eraseCount %d\r\n", sectorNumber, eraseCount);
    return isValid() && getFreeMemoryStartOffset() <= 16;
  }

  bool SecureSector::write(FlashWriteBlock* block)
  {
    if (!headerValid) return false;
    auto blockIndex = getFirstFreeBlock();
    if (blockIndex >= getMaxBlockCount()) return false;
    const uint8_t* address = getBlockAddress(blockIndex);
    uint8_t* pageAddress = getPageAddress(blockIndex);
    uint32_t flashOffset = (uint32_t)(pageAddress - XIP_BASE);
    uint8_t bufferOffset = address - pageAddress;
    memcpy(buffer, pageAddress, FLASH_PAGE_SIZE);
    memcpy(buffer + bufferOffset, block->getBuffer(), 8);
    PFS_LOG(3, "writing block at flash address %X\r\n", (unsigned)(uintptr_t)address);
    FlashStorage::beginFlashAccess();
    uint32_t ints = save_and_disable_interrupts();
    flash_range_program(flashOffset, buffer, FLASH_PAGE_SIZE);
    restore_interrupts(ints);
    FlashStorage::endFlashAccess();
    if (memcmp(address, block->getBuffer(), 8) != 0)
    {
      PFS_LOG(1, "verify of block at flash address %X failed\r\n", (unsigned)(uintptr_t)address);
      return false;
    }
    return true;
  }

  bool SecureSector::hasFreeBlock() const
  {
    return headerValid && getFirstFreeBlock() < getMaxBlockCount();
  }

  uint16_t SecureSector::getFirstFreeBlock() const
  {
    if (!headerValid) return 0;     // content of a sector without valid header must not be used
    return ((getFreeMemoryStartOffset() + 7) / 8) - 2;
  }

  uint8_t* SecureSector::getBlockAddress(uint16_t blockIndex) const
  {
    return (uint8_t*)XIP_BASE + sectorNumber * FLASH_SECTOR_SIZE + 16 + blockIndex * 8;
  }

  uint8_t* SecureSector::getPageAddress(uint16_t blockIndex) const
  {
    uint16_t sectorOffset = 16 + blockIndex * 8;
    return (uint8_t*)XIP_BASE + sectorNumber * FLASH_SECTOR_SIZE + (sectorOffset / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE;
  }

  uint16_t SecureSector::getMaxBlockCount() const
  {
    return (FLASH_SECTOR_SIZE - 16) / 8;
  }

#if FSC_LEVEL>0
  void SecureSector::dump() const
  {
    FlashStorage::dumpMemory((uint8_t*)XIP_BASE + sectorNumber * FLASH_SECTOR_SIZE, FLASH_SECTOR_SIZE);
  }

  void SecureSector::dumpPage(uint8_t pageId) const
  {
    FlashStorage::dumpMemory((uint8_t*)XIP_BASE + sectorNumber * FLASH_SECTOR_SIZE + pageId * FLASH_PAGE_SIZE, FLASH_PAGE_SIZE);
  }

  void SecureSector::dumpBuffer() const
  {
    FlashStorage::dumpMemory(buffer, FLASH_PAGE_SIZE);
  }
#endif

  uint16_t SecureSector::getFreeMemoryStartOffset() const
  {
    uint8_t* addr = (uint8_t*)XIP_BASE + sectorNumber * FLASH_SECTOR_SIZE;
    for (int index = FLASH_SECTOR_SIZE - 1; index >= 0; index--)
    {
      if (*(addr + index) != 0xff) return index + 1;
    }
    return 0;
  }

  bool SecureSector::isEmpty() const
  {
    if (getFreeMemoryStartOffset() == 0)
    {
      PFS_LOG(4, "Sector %d is empty\r\n", sectorNumber);
      return true;
    }
    return false;
  }

  void SecureSector::setCRC(uint16_t offset, uint16_t length)
  {
    uint16_t crc = CRC::crc16(buffer + offset, length);
    *(buffer + offset + length) = crc >> 8;
    *(buffer + offset + length + 1) = crc & 0xff;
    PFS_LOG(5, "set CRC sector %d at address %X with length %d: crc=%04X\r\n", sectorNumber, (unsigned)(uintptr_t)(buffer + offset), length, crc);
  }
}