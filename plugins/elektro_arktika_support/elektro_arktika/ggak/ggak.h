#pragma once

/**
 * @file ggak.h
 */

#include "common/big_endian.h"
#include <cstddef>
#include <cstdint>

namespace elektro_arktika
{
    namespace ggak
    {
        struct GGAKFrame
        {
            uint8_t sync[4];
            uint8_t id;
            be_uint16_t master_counter;
            be_uint16_t channel_counter;
            be_uint32_t timestamp;
            uint8_t payload[209];
            be_uint16_t crc;
        };
        static_assert(sizeof(GGAKFrame) == 224, "GGAKFrame must not have any padding!");

        double getTimestamp(GGAKFrame *frm);
        bool checkCRC(GGAKFrame *frm);
    } // namespace ggak
} // namespace elektro_arktika