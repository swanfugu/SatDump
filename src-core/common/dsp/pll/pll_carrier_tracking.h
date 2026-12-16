#pragma once

#include "common/dsp/block.h"
#include <atomic>
#include <cmath>

/*
PLL syncing against a center carrier, and bringing it to DC
*/
namespace dsp
{
    class PLLCarrierTrackingBlock : public Block<complex_t, complex_t>
    {
    private:
        float d_max_freq, d_min_freq;
        float d_damping, d_loop_bw;
        float d_alpha, d_beta;
        float d_phase, d_freq;
        std::atomic<float> reset_freq{NAN};

        void work();

    public:
        PLLCarrierTrackingBlock(std::shared_ptr<dsp::stream<complex_t>> input, float loop_bw, float max, float min);

        float getFreq() { return d_freq; }

        // Go back to a given frequency, from any thread. Applied on the next buffer
        void reset(float freq) { reset_freq = freq; }
    };
}