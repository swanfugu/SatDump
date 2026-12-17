#pragma once

#include "common/dsp/complex.h"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace satdump
{
    /*
    Makes a received signal audible, in real time. Filled by a demodulator, and
    played by the signal monitor. Costs nothing unless it is enabled.

    - Radio : what a SSB receiver tuned on the signal would play. As satellite signals are much
      wider than what can be heard, this is a slice a few kHz wide. If the signal has a carrier it is
      heard as a whistle, with its doppler. The receiver is retuned when it gets out of range.
    - Data : the demodulated symbols, played as they are. When there are more symbols
      than audio samples, they are averaged.
    */
    class SignalAudioTap
    {
    public:
        enum Mode
        {
            MODE_OFF,
            MODE_RADIO,
            MODE_DATA,
        };

        static const int SAMPLERATE = 48000;

        // Called by the demodulator. Can be 2 different threads
        std::atomic<float> carrier_freq{0}; // In Hz, from the center
        void pushRadio(const complex_t *samples, int nsamples, double samplerate);
        void pushData(const complex_t *symbols, int nsymbols, double symbolrate);
        void pushData(const float *symbols, int nsymbols, double symbolrate);

        // Called by the player
        void setMode(Mode m);
        void setLocked(bool v) { locked = v; }
        void read(float *out, int nsamples); // Silence if there is nothing (yet)

    private:
        std::atomic<int> mode{MODE_OFF};
        std::atomic<bool> locked{false};

        // Averages down (or repeats up) to the audio samplerate
        template <typename T>
        struct Rebinner
        {
            T acc = T();
            double fill = 0;
            template <typename F>
            void push(T v, double length, F out);
        };

        // Radio
        Rebinner<complex_t> radio_rebin;
        double tuned_freq = 0, mix_phase = 0, bfo_phase = 0;
        std::vector<float> filter;
        std::vector<complex_t> history;
        size_t history_pos = 0;

        // Data
        Rebinner<float> data_rebin;

        // Output
        struct Levels
        {
            float dc = 0, power = 0;
            float apply(float v);
        };
        Levels radio_levels, data_levels;

        std::mutex mtx;
        std::vector<float> fifo;
        bool playing = false;
        void write(const std::vector<float> &samples);
    };
}
