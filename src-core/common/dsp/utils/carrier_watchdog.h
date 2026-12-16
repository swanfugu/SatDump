#pragma once

#include <deque>

namespace dsp
{
    /*
    Brings carrier recovery loops back after the signal was lost.

    With nothing to track, a PLL or Costas loop follows the noise, and can end up anywhere
    in its range. It may then settle on a spur or sideband, and stay there even once the signal
    is back. Until now, the only way out was to restart the demodulator.

    This keeps track of the frequency (and its drift, as doppler won't stop during a fade) while
    the signal is good. Once lost, it periodically asks for the loop to be brought back there,
    and also tries slightly around it, until the signal is recovered.

    All frequencies are in rad/sample.
    */
    class CarrierWatchdog
    {
    public:
        CarrierWatchdog(double symbolrate, float loop_bw, float max_freq);

        /*
        To be called for each block of symbols.
        - sync : 1 if a decoder is synced on this signal, 0 if not, -1 if not known

        Returns true if the loop has to be reset, to the frequency in new_freq
        */
        bool update(int nsymbols, float freq, float snr, int sync, float &new_freq);

        int getResets() { return total_resets; }

    private:
        const double symbolrate;
        const float max_freq, search_step;
        const double retry_time;   // Between two attempts, with no usable signal
        const double no_sync_time; // Same, if there is a signal but it can't be decoded

        struct Point
        {
            double time;
            float freq;
        };

        double time = 0;
        double last_good = 0, last_reset = 0, usable_since = -1, weak_since = 0;
        bool lost = false;
        double good_snr = -1;
        int attempt = 0, unexpected_attempts = 0, total_resets = 0;

        std::deque<Point> history;
        double avg_freq = 0, avg_count = 0;

        float predictFrequency();
    };
}
