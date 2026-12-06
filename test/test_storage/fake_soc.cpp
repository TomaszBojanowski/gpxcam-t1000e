#include "fake_soc.h"

#include <Arduino.h>
#include <nrf_soc.h>

namespace fake_soc {

bool randomAvailable = true;
uint32_t availableAtMs = 0;

namespace {
uint8_t next = 0x11;
}

void reset()
{
    randomAvailable = true;
    availableAtMs = 0;
    next = 0x11;
}

} // namespace fake_soc

uint32_t sd_rand_application_bytes_available_get(uint8_t *p_bytes_available)
{
    *p_bytes_available = fake_soc::randomAvailable && millis() >= fake_soc::availableAtMs ? 16 : 0;
    return NRF_SUCCESS;
}

uint32_t sd_rand_application_vector_get(uint8_t *p_buff, uint8_t length)
{
    for (uint8_t i = 0; i < length; i++)
        p_buff[i] = fake_soc::next++;
    return NRF_SUCCESS;
}
