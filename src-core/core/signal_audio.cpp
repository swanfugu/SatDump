#include "signal_audio.h"
#include <algorithm>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace satdump
{
    namespace
    {
        // Audible range of the radio
        const double AUDIO_CENTER = 2500, AUDIO_HALF_WIDTH = 2200;
        // Pitch of the carrier. The receiver is retuned when it gets out of this
        const double PITCH_MIN = 400, PITCH_MAX = 2600, PITCH_MARGIN = 300;

        const size_t FIFO_START = SignalAudioTap::SAMPLERATE / 10;   // Don't start with less
        const size_t FIFO_MAX = SignalAudioTap::SAMPLERATE / 2;      // Skip some if we get late
        const size_t FIFO_TARGET = SignalAudioTap::SAMPLERATE / 5;
    }

    template <typename T>
    template <typename F>
    void SignalAudioTap::Rebinner<T>::push(T v, double length, F out)
    {
        while (length > 0)
        {
            double take = (std::min)(length, 1.0 - fill);
            acc = acc + v * float(take);
            fill += take;
            length -= take;
            if (fill > 1.0 - 1e-9)
            {
                out(acc);
                acc = T();
                fill = 0;
            }
        }
    }

    // Removes DC, and keeps the volume constant
    float SignalAudioTap::Levels::apply(float v)
    {
        dc += (v - dc) * 0.003f;
        v -= dc;
        power += (v * v - power) * 0.0001f;
        if (!std::isfinite(power) || !std::isfinite(dc))
            power = dc = v = 0;
        return (std::max)(-1.0f, (std::min)(1.0f, v * 0.2f / sqrtf(power + 1e-6f)));
    }

    void SignalAudioTap::pushRadio(const complex_t *samples, int nsamples, double samplerate)
    {
        if (mode != MODE_RADIO || samplerate <= 0)
            return;

        if (filter.empty()) // Low pass, at the audio samplerate
        {
            const int ntaps = 129;
            double sum = 0;
            for (int i = 0; i < ntaps; i++)
            {
                double t = i - ntaps / 2, fc = AUDIO_HALF_WIDTH / SAMPLERATE;
                double tap = (t == 0 ? 2 * fc : sin(2 * M_PI * fc * t) / (M_PI * t)) * (0.54 - 0.46 * cos(2 * M_PI * i / (ntaps - 1)));
                filter.push_back(tap);
                sum += tap;
            }
            for (float &tap : filter)
                tap /= sum;
            history.assign(ntaps, complex_t(0, 0));
            tuned_freq = carrier_freq + AUDIO_CENTER - PITCH_MAX + PITCH_MARGIN;
        }

        // Only trust the frequency if there is a signal, otherwise it is looking for one
        if (locked)
        {
            double carrier = carrier_freq;
            double pitch = carrier - tuned_freq + AUDIO_CENTER;
            if (pitch < PITCH_MIN)
                tuned_freq = carrier + AUDIO_CENTER - PITCH_MAX + PITCH_MARGIN;
            else if (pitch > PITCH_MAX)
                tuned_freq = carrier + AUDIO_CENTER - PITCH_MIN - PITCH_MARGIN;
        }

        std::vector<float> audio;
        const double length = SAMPLERATE / samplerate;
        const double step = -2 * M_PI * tuned_freq / samplerate;
        const complex_t rotation(cos(step), sin(step));
        complex_t osc(cos(mix_phase), sin(mix_phase));

        for (int i = 0; i < nsamples; i++)
        {
            complex_t sample = samples[i];
            radio_rebin.push(sample * osc, length, [&](complex_t v)
                             {
                                 history[history_pos] = v;
                                 history_pos = (history_pos + 1) % history.size();
                                 complex_t f(0, 0);
                                 for (size_t t = 0; t < filter.size(); t++)
                                     f = f + history[(history_pos + t) % history.size()] * filter[t];
                                 bfo_phase = fmod(bfo_phase + 2 * M_PI * AUDIO_CENTER / SAMPLERATE, 2 * M_PI);
                                 audio.push_back(radio_levels.apply(f.real * cosf(bfo_phase) - f.imag * sinf(bfo_phase))); });
            osc = osc * rotation;
            if ((i & 1023) == 1023) // Don't let errors build up
                osc = osc * float(1.0 / sqrt(osc.real * osc.real + osc.imag * osc.imag));
        }
        mix_phase = fmod(mix_phase + step * nsamples, 2 * M_PI);

        write(audio);
    }

    void SignalAudioTap::pushData(const float *symbols, int nsymbols, double symbolrate)
    {
        if (mode != MODE_DATA || symbolrate <= 0)
            return;

        std::vector<float> audio;
        const double length = SAMPLERATE / symbolrate;
        for (int i = 0; i < nsymbols; i++)
            data_rebin.push(symbols[i], length, [&](float v)
                            { audio.push_back(data_levels.apply(v)); });
        write(audio);
    }

    void SignalAudioTap::pushData(const complex_t *symbols, int nsymbols, double symbolrate)
    {
        if (mode != MODE_DATA)
            return;

        std::vector<float> real(nsymbols);
        for (int i = 0; i < nsymbols; i++)
            real[i] = symbols[i].real;
        pushData(real.data(), nsymbols, symbolrate);
    }

    void SignalAudioTap::setMode(Mode m)
    {
        if (mode.exchange(m) == m)
            return;
        std::lock_guard<std::mutex> lock(mtx);
        fifo.clear();
        playing = false;
    }

    void SignalAudioTap::write(const std::vector<float> &samples)
    {
        std::lock_guard<std::mutex> lock(mtx);
        fifo.insert(fifo.end(), samples.begin(), samples.end());
        if (fifo.size() > FIFO_MAX)
            fifo.erase(fifo.begin(), fifo.end() - FIFO_TARGET);
    }

    void SignalAudioTap::read(float *out, int nsamples)
    {
        std::lock_guard<std::mutex> lock(mtx);
        if (!playing && fifo.size() >= FIFO_START)
            playing = true;

        int available = playing ? (std::min)(nsamples, int(fifo.size())) : 0;
        std::copy(fifo.begin(), fifo.begin() + available, out);
        std::fill(out + available, out + nsamples, 0.0f);
        fifo.erase(fifo.begin(), fifo.begin() + available);

        if (available < nsamples)
            playing = false;
    }
}
