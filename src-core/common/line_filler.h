#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

/*
Utilities to restore missing scan lines in line-by-line instruments (HRPT & co).

Those readers simply append every line they receive, so a line lost to a signal
drop-out is not black, it is absent. Hence, before anything can be interpolated,
one first has to find out where lines are missing. This is done from the
timestamps, which (with no FEC on HRPT!) may themselves be corrupted.
*/
namespace satdump
{
    struct LineMap
    {
        std::vector<int> source;        // For each output line, the input line to use or -1 if missing
        std::vector<double> timestamps; // For each output line. -1 if there was no usable timestamp at all
        size_t inserted = 0;            // Lines that were not in the input
        size_t discarded = 0;           // Lines that were in the input, but corrupted

        bool changed() const { return inserted > 0 || discarded > 0; }

        // Lines left black, because the gap was too long to interpolate
        template <typename IMG>
        std::vector<int> black_lines(IMG &img) const
        {
            std::vector<int> lines;
            for (size_t y = 0; y < source.size() && y < img.height(); y++)
            {
                bool black = source[y] == -1;
                for (size_t x = 0; black && x < img.width(); x++)
                    black = img.get(0, x, y) == 0;
                if (black)
                    lines.push_back(y);
            }
            return lines;
        }
    };

    /*
    Locate missing lines.
    - times      : timestamp of each line, in seconds. Negative if invalid
    - bad        : lines known to be corrupted, to be replaced. Can be empty
    - period     : nominal time between two lines, in seconds
    - drop_torn  : discard the line right before a gap. To be used if the deframer can
                   complete a truncated line with data from whatever came after
    - max_gap    : gaps over this many lines are not trusted, and left as-is
    */
    inline LineMap find_missing_lines(const std::vector<double> &times, std::vector<bool> bad, double period, bool drop_torn, int max_gap = 3000)
    {
        const int n = times.size();
        const int window = 512;       // How far to look back for the previous good timestamp
        const double tolerance = 0.35; // Maximum timing error, in lines
        bad.resize(n, false);

        // Lines missing between a and b, or -1 if their timestamps do not agree.
        // Only ever compares nearby lines, so errors on the period do not add up.
        auto missing_between = [&](int a, int b) -> int
        {
            double extra = (times[b] - times[a]) / period - (b - a);
            double rounded = std::round(extra);
            if (rounded < 0 || rounded > max_gap)
                return -1;
            if (rounded < 100 && std::abs(extra - rounded) > tolerance)
                return -1;
            return rounded;
        };

        // Find the longest chain of lines with coherent timestamps. Jumps have a cost, so
        // that a few corrupted timestamps can't introduce one.
        std::vector<float> score(n, 0);
        std::vector<int> previous(n, -1);
        int last = -1;
        for (int i = 0; i < n; i++)
        {
            if (!(times[i] >= 0))
                continue;

            score[i] = 1;
            for (int j = i - 1; j >= 0 && j >= i - window; j--)
            {
                if (!(times[j] >= 0))
                    continue;
                int missing = missing_between(j, i);
                if (missing < 0)
                    continue;
                float new_score = score[j] + 1 - (std::min)(2.0f, missing * 0.25f);
                if (new_score > score[i])
                {
                    score[i] = new_score;
                    previous[i] = j;
                }
            }

            if (last == -1 || score[i] > score[last])
                last = i;
        }

        LineMap map;

        std::vector<int> chain;
        for (int i = last; i != -1; i = previous[i])
            chain.push_back(i);
        std::reverse(chain.begin(), chain.end());

        auto push = [&](int line, double time)
        {
            if (line != -1 && bad[line])
            {
                line = -1;
                map.discarded++;
            }
            map.source.push_back(line);
            map.timestamps.push_back(time);
        };

        // Not enough to work with, keep lines as they are
        if (chain.size() < 2)
        {
            for (int i = 0; i < n; i++)
                push(i, times[i] >= 0 ? times[i] : -1);
            return map;
        }

        for (int i = 0; i < chain[0]; i++)
            push(i, times[chain[0]] - (chain[0] - i) * period);

        for (size_t c = 0; c + 1 < chain.size(); c++)
        {
            int a = chain[c], b = chain[c + 1];
            int missing = missing_between(a, b);
            int between = b - a - 1;
            double step = (times[b] - times[a]) / double(between + missing + 1);

            if (missing > 0)
            {
                if (drop_torn)
                    bad[a + between] = true; // Last line before the gap

                // We can't tell on which side of the gap those belong. If there's only a few of them, better drop them
                if (between <= 4)
                    for (int i = a + 1; i < b; i++)
                        bad[i] = true;
            }

            push(a, times[a]);
            for (int i = 1; i <= between; i++)
                push(a + i, times[a] + i * step);
            for (int i = 1; i <= missing; i++)
                push(-1, times[a] + (between + i) * step);
            map.inserted += missing;
        }

        for (int i = last; i < n; i++)
            push(i, times[last] + (i - last) * period);

        return map;
    }

    /*
    Find scrambled lines (eg, the deframer lost alignment halfway through), which have nothing
    to do with the lines around them. Lines that are merely noisy are kept.
    Values are expected to be scaled to 16-bits.
    */
    inline std::vector<bool> find_scrambled_lines(const std::vector<const std::vector<uint16_t> *> &channels, size_t width, size_t lines)
    {
        const int radius = 3, blocks = 8;
        const int threshold = 9600; // 150 on 10-bits
        std::vector<bool> scrambled(lines, false);
        if (lines < size_t(radius * 2 + 1))
            return scrambled;

        for (size_t y = 0; y < lines; y++)
        {
            size_t first = std::min<size_t>(y < size_t(radius) ? 0 : y - radius, lines - (radius * 2 + 1));
            for (int b = 0; b < blocks && !scrambled[y]; b++)
            {
                size_t wrong = 0, total = 0;
                for (auto &channel : channels)
                {
                    for (size_t x = b * width / blocks; x < (b + 1) * width / blocks; x++)
                    {
                        std::array<uint16_t, radius * 2 + 1> column;
                        for (int i = 0; i < radius * 2 + 1; i++)
                            column[i] = (*channel)[(first + i) * width + x];
                        std::nth_element(column.begin(), column.begin() + radius, column.end());
                        wrong += std::abs(int((*channel)[y * width + x]) - int(column[radius])) > threshold;
                        total++;
                    }
                }
                scrambled[y] = wrong * 10 > total * 4; // Over 40%
            }
        }

        return scrambled;
    }

    /*
    Rebuild a channel following a LineMap, interpolating between the lines above and below up
    to max_fill lines. Anything else is left black.
    Lines next to a drop-out are usually noisy, and interpolating from them directly would smear
    every wrong pixel over the entire gap. Hence, outliers are first replaced using the lines nearby.
    Lines that were received are never modified.
    */
    inline std::vector<uint16_t> fill_missing_lines(const std::vector<uint16_t> &input, size_t width, const LineMap &map, size_t max_fill)
    {
        const int height = map.source.size();
        std::vector<uint16_t> output(width * height, 0);

        auto is_empty = [&](int y)
        {
            for (size_t x = 0; x < width; x++)
                if (output[y * width + x] != 0)
                    return false;
            return true;
        };

        for (int y = 0; y < height; y++)
            if (map.source[y] != -1)
                std::copy_n(input.begin() + size_t(map.source[y]) * width, width, output.begin() + y * width);

        // Clean version of line y, also using the ones after it in the given direction (away from the gap)
        auto clean_edge = [&](int y, int direction)
        {
            std::vector<int> rows;
            for (int i = 0; i < 12 && rows.size() < 5; i++)
            {
                int row = y + i * direction;
                if (row < 0 || row >= height)
                    break;
                if (map.source[row] != -1 && !is_empty(row))
                    rows.push_back(row);
            }

            std::vector<uint16_t> edge(width), samples;
            for (int x = 0; x < (int)width; x++)
            {
                samples.clear();
                for (int row : rows)
                    for (int c = (std::max)(0, x - 1); c <= std::min<int>(width - 1, x + 1); c++)
                        samples.push_back(output[size_t(row) * width + c]);

                auto middle = samples.begin() + samples.size() / 2;
                std::nth_element(samples.begin(), middle, samples.end());
                int median = *middle;
                for (uint16_t &v : samples)
                    v = std::abs(int(v) - median);
                std::nth_element(samples.begin(), middle, samples.end());

                int value = output[size_t(y) * width + x];
                // 3 sigmas, with a minimum of 8 on 10-bits
                edge[x] = std::abs(value - median) > (std::max)(512.0, 3 * 1.4826 * *middle) ? median : value;
            }
            return edge;
        };

        int last_good = -1;
        for (int y = 0; y < height; y++)
        {
            if (map.source[y] == -1)
                continue;

            int range = y - last_good;
            // A fully black line means the channel was off (eg, AVHRR 3a/3b), don't fade into it
            if (last_good != -1 && range > 1 && range - 1 <= (int)max_fill && !is_empty(last_good) && !is_empty(y))
            {
                std::vector<uint16_t> above = clean_edge(last_good, -1), below = clean_edge(y, 1);
                for (int i = 1; i < range; i++)
                {
                    float percent = float(i) / float(range);
                    for (size_t x = 0; x < width; x++)
                        output[size_t(last_good + i) * width + x] = std::lround((1.0f - percent) * above[x] + percent * below[x]);
                }
            }
            last_good = y;
        }

        return output;
    }

    // Closest usable input line for each output line, for metadata that can't be interpolated. -1 if there is none
    inline std::vector<int> closest_lines(const LineMap &map)
    {
        const int height = map.source.size();
        std::vector<int> closest(height, -1), distance(height, height + 1);
        for (int y = 0, l = -1; y < height; y++)
        {
            if (map.source[y] != -1)
                l = y;
            if (l != -1)
                closest[y] = map.source[l], distance[y] = y - l;
        }
        for (int y = height - 1, l = -1; y >= 0; y--)
        {
            if (map.source[y] != -1)
                l = y;
            if (l != -1 && l - y < distance[y])
                closest[y] = map.source[l], distance[y] = l - y;
        }
        return closest;
    }
} // namespace satdump
