#pragma once

#include <cstdint>
#include <vector>
#include "common/line_filler.h"
#include "common/image/image.h"

namespace meteor
{
    namespace msumr
    {
        class MSUMRReader
        {
        private:
            std::vector<uint16_t> channels[6];

        public:
            std::vector<uint16_t> calibration_info[6][2];

        public:
            MSUMRReader();
            ~MSUMRReader();
            int lines;
            void work(uint8_t *buffer);
            image::Image getChannel(int channel);
            std::vector<bool> findScrambledLines();
            image::Image getChannelFilled(int channel, const satdump::LineMap &map, size_t max_fill);
        };
    } // namespace msumr
} // namespace meteor