#include "carrier_watchdog.h"
#include <algorithm>
#include <cmath>

namespace dsp
{
    namespace
    {
        const double HISTORY_STEP = 0.5;      // Seconds
        const double HISTORY_LENGTH = 30;     // Seconds
        const double HISTORY_UNTRUSTED = 1.5; // Right before a loss, the loop may be off already
        const double MAX_PREDICTION = 120;    // Seconds
        const int MAX_SEARCH = 5;             // Steps, on each side
        const float LEARN_SNR = 4;            // dB, to trust a signal if there's no decoder to confirm it
        const double LOST_AFTER = 0.5;        // Seconds
        const int MAX_UNEXPECTED = 120;       // Attempts before accepting a signal at another frequency
    }

    CarrierWatchdog::CarrierWatchdog(double symbolrate, float loop_bw, float max_freq)
        : symbolrate(symbolrate),
          max_freq(max_freq),
          search_step(loop_bw * 2),
          retry_time(std::max(1.0, 8000.0 / symbolrate)),
          no_sync_time(std::max(15.0, 100000.0 / symbolrate))
    {
    }

    float CarrierWatchdog::predictFrequency()
    {
        // Nothing known yet, so do the same as when starting
        if (history.size() == 0)
            return 0;

        // Ignore the last points, unless that's all there is
        size_t count = history.size();
        while (count > 1 && history[count - 1].time > last_good - HISTORY_UNTRUSTED)
            count--;

        // Linear fit
        double mean_t = 0, mean_f = 0;
        for (size_t i = 0; i < count; i++)
            mean_t += history[i].time / count, mean_f += history[i].freq / count;

        double num = 0, den = 0;
        for (size_t i = 0; i < count; i++)
        {
            num += (history[i].time - mean_t) * (history[i].freq - mean_f);
            den += (history[i].time - mean_t) * (history[i].time - mean_t);
        }

        // Only use the drift if it clearly is one, and not just noise
        double slope = den > 0 ? num / den : 0, residuals = 0;
        for (size_t i = 0; i < count; i++)
        {
            double error = history[i].freq - mean_f - slope * (history[i].time - mean_t);
            residuals += error * error;
        }
        bool has_drift = count >= 20 && den > 0 && std::abs(slope) > 5 * std::sqrt(residuals / (count - 2) / den);

        if (!has_drift)
        {
            size_t used = std::min<size_t>(count, 20);
            double f = 0;
            for (size_t i = count - used; i < count; i++)
                f += history[i].freq / used;
            return f;
        }

        double target = (std::min)(time, history[count - 1].time + MAX_PREDICTION);
        return mean_f + slope * (target - mean_t);
    }

    bool CarrierWatchdog::update(int nsymbols, float freq, float snr, int sync, float &new_freq)
    {
        time += nsymbols / symbolrate;

        if (!std::isfinite(snr))
            snr = 0;

        // Noise and spurs are usually well under 2dB. As what is usable depends on the
        // signal, adapt to what was seen when it was good.
        float threshold = good_snr < 0 ? 2.0f : (std::max)(1.5, (std::min)(3.0, good_snr * 0.5));
        bool has_signal = snr >= threshold;

        // A sudden drop means the signal is gone, even if something else (such as a spur) still
        // gives a decent SNR. Slow changes are followed by good_snr
        bool is_strong = has_signal && (good_snr < 0 || snr >= good_snr * 0.75);

        // The frequency of a real signal is only drifting slowly. So if it suddenly is elsewhere, this is the loop
        // wandering off or following something else, no matter how good the SNR is
        bool unexpected = false;
        if (has_signal && sync != 1 && history.size() > 0)
        {
            double tolerance = search_step * (3 + (time - last_good) / 20.0);
            unexpected = std::abs(freq - predictFrequency()) > tolerance;

            // With only a few seconds known, the loop may just have been settling at first. Otherwise, only
            // give up on the known frequency after a long time, in case the user changed it
            bool settling = history.back().time - history.front().time < 5;
            if (unexpected && (settling || (is_strong && unexpected_attempts >= MAX_UNEXPECTED)))
            {
                history.clear();
                unexpected = false;
            }
        }

        if (has_signal && !unexpected)
        {
            if (usable_since < 0)
                usable_since = time;
        }
        else
            usable_since = -1;

        if (usable_since < 0 || is_strong)
            weak_since = time;

        // If we can know if it's decodable, go with that. Otherwise, it has to be as good as before, or stay for a while
        bool good = sync == 1 || (sync == -1 && has_signal && !unexpected && (is_strong || time - weak_since >= no_sync_time));

        // Never learn from a doubtful signal, as it would then be mistaken for the real one. Leave things as they are
        if (good && sync != 1 && good_snr < 0 && snr < LEARN_SNR)
        {
            last_good = time;
            return false;
        }

        if (good)
        {
            lost = false;
            last_good = time;
            attempt = unexpected_attempts = 0;

            if (has_signal)
            {
                double a = is_strong ? (std::min)(1.0, (nsymbols / symbolrate) / 5.0) : 1.0;
                good_snr = good_snr < 0 ? snr : good_snr * (1 - a) + snr * a;

                if (std::isfinite(freq))
                    avg_freq += freq, avg_count++;

                if (avg_count > 0 && (history.size() == 0 || time - history.back().time >= HISTORY_STEP))
                {
                    // Older data is of no use after a long interruption
                    if (history.size() > 0 && time - history.back().time > HISTORY_LENGTH)
                        history.clear();
                    history.push_back({time, float(avg_freq / avg_count)});
                    avg_freq = avg_count = 0;
                    while (history.front().time < time - HISTORY_LENGTH)
                        history.pop_front();
                }
            }

            return false;
        }

        if (time - last_good > LOST_AFTER)
            lost = true;
        avg_freq = avg_count = 0;

        // Either there's nothing there (or the wrong thing), or there seems to be a signal but it
        // can't be decoded, in which case be a lot more patient
        double wait = usable_since < 0 ? retry_time : no_sync_time;
        if (history.size() == 0) // Still looking for it, this can take a while if it's weak and off-frequency
            wait = (std::max)(wait, retry_time * 8);
        if (time - (std::max)({last_good, last_reset, usable_since}) < wait)
            return false;
        if (unexpected && is_strong)
            unexpected_attempts++;

        // One attempt out of two is at the expected frequency, others are further and further on each side
        float offset = 0;
        if (attempt % 2 == 1)
        {
            int n = (attempt / 2) % (MAX_SEARCH * 2);
            offset = search_step * (n / 2 + 1) * (n % 2 == 0 ? 1 : -1);
        }
        attempt++;
        total_resets++;
        last_reset = time;

        new_freq = (std::max)(-max_freq, (std::min)(max_freq, predictFrequency() + offset));
        return true;
    }
}
