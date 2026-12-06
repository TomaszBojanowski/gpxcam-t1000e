#include "fake_flash.h"

#include <sys/mman.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Arduino.h>
#include <flash/flash_nrf5x.h>

namespace fake_flash {

int resets = 0;
uint32_t resetAtMs = 0;
uint32_t nowMs = 0;

namespace {

uint8_t *area = nullptr;
int writeFailsAfter = -1; // the writes that still go through before one fails; -1: none fails
bool flushLosesPower = false;
uint32_t eraseFailsAt = 0;
// The page the core's cache holds (flash_cache.c): its address and its bytes; 0: none.
uint32_t cachedPage = 0;
uint8_t cache[FLASH_NRF52_PAGE_SIZE];

void map()
{
    if (area != nullptr)
        return;
    void *at = mmap(reinterpret_cast<void *>(START), END - START, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (at != reinterpret_cast<void *>(START)) {
        printf("fake_flash: cannot map 0x%05X-0x%05X\n", (unsigned)START, (unsigned)END);
        exit(1);
    }
    area = static_cast<uint8_t *>(at);
}

} // namespace

uint8_t *at(uint32_t address)
{
    map();
    return area + (address - START);
}

void failNextWrite(int skip)
{
    writeFailsAfter = skip;
}

void losePowerInNextFlush()
{
    flushLosesPower = true;
}

void failEraseAt(uint32_t page)
{
    eraseFailsAt = page;
}

void reset()
{
    map();
    memset(area, 0xFF, END - START);
    writeFailsAfter = -1;
    flushLosesPower = false;
    eraseFailsAt = 0;
    cachedPage = 0;
    resets = 0;
    resetAtMs = 0;
    nowMs = 0;
}

} // namespace fake_flash

using namespace fake_flash;

uint32_t millis()
{
    return fake_flash::nowMs;
}

void delay(uint32_t ms)
{
    fake_flash::nowMs += ms;
}

void NVIC_SystemReset()
{
    fake_flash::resets++;
    fake_flash::resetAtMs = fake_flash::nowMs;
}

int flash_nrf5x_write(uint32_t dst, void const *src, uint32_t len)
{
    if (writeFailsAfter >= 0 && writeFailsAfter-- == 0)
        return 0;
    const uint32_t page = dst - dst % FLASH_NRF52_PAGE_SIZE;
    if (cachedPage != page) {
        flash_nrf5x_flush();
        memcpy(cache, at(page), sizeof(cache));
        cachedPage = page;
    }
    memcpy(cache + (dst - page), src, len);
    return (int)len;
}

void flash_nrf5x_flush(void)
{
    if (cachedPage == 0)
        return;
    memset(at(cachedPage), 0xFF, FLASH_NRF52_PAGE_SIZE);
    if (flushLosesPower)
        flushLosesPower = false;
    else
        memcpy(at(cachedPage), cache, FLASH_NRF52_PAGE_SIZE);
    cachedPage = 0;
}

bool flash_nrf5x_erase(uint32_t addr)
{
    if (addr == eraseFailsAt)
        return false;
    memset(at(addr), 0xFF, FLASH_NRF52_PAGE_SIZE);
    return true;
}
