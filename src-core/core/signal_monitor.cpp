#define SATDUMP_DLL_EXPORT 1
#include "signal_monitor.h"
#include "common/audio/audio_sink.h"
#include "common/utils.h"
#include "core/config.h"
#include "core/module.h"
#include "logger.h"
#include <chrono>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace satdump
{
    SATDUMP_DLL SignalMonitorSettings signal_monitor_settings;

    namespace
    {
        const char *sound_names[SignalMonitorSettings::SOUND_COUNT] = {"off", "tone", "radio", "data"};

        std::mutex tracking_provider_mtx;
        std::function<nlohmann::json()> tracking_provider;

        // Only one pipeline at a time can use the speakers
        std::atomic<bool> audio_in_use{false};
    }

    int SignalMonitorSettings::soundFromName(std::string name)
    {
        for (int i = 0; i < SOUND_COUNT; i++)
            if (name == sound_names[i])
                return i;
        return SOUND_OFF;
    }

    void SignalMonitorSettings::load()
    {
        try
        {
            if (!config::main_cfg.contains("user") || !config::main_cfg["user"].contains("signal_monitor"))
                return;
            auto &cfg = config::main_cfg["user"]["signal_monitor"];
            sound = soundFromName(cfg.value("sound", "off"));
            alarm = cfg.value("alarm", false);
            log = cfg.value("log", true);
            volume = cfg.value("volume", 0.3f);
        }
        catch (std::exception &e)
        {
            logger->warn("Invalid signal monitor settings! %s", e.what());
        }
    }

    void SignalMonitorSettings::save()
    {
        auto &cfg = config::main_cfg["user"]["signal_monitor"];
        cfg["sound"] = sound_names[sound];
        cfg["alarm"] = alarm.load();
        cfg["log"] = log.load();
        cfg["volume"] = volume.load();
        config::saveUserConfig();
    }

    float SignalToneGenerator::snrToFrequency(float snr)
    {
        if (!std::isfinite(snr))
            snr = 0;
        return 200.0f * powf(2.0f, (std::max)(0.0f, (std::min)(20.0f, snr)) / 5.0f);
    }

    void SignalToneGenerator::notify(Event e)
    {
        event = e;
        event_time = 0;
    }

    void SignalToneGenerator::generate(int16_t *out, int nsamples, int samplerate, bool tone, bool locked, float snr, float volume)
    {
        const double step = 1.0 / samplerate;
        const double target = snrToFrequency(snr);
        if (frequency == 0)
            frequency = target;

        for (int i = 0; i < nsamples; i++)
        {
            double wanted_gain = 0;

            // Glide towards the current SNR, over about 50ms
            frequency += (target - frequency) * (std::min)(1.0, step / 0.05);
            double freq = frequency;

            if (tone) // Steady when locked, pulsing when not
                wanted_gain = (locked || fmod(time, 0.25) < 0.125) ? 0.5 : 0;

            if (event == EVENT_LOST) // Three falling beeps
            {
                if (event_time >= 0.75)
                    event = EVENT_NONE;
                else
                {
                    freq = 1400 - 400 * int(event_time / 0.25);
                    wanted_gain = fmod(event_time, 0.25) < 0.18 ? 1 : 0;
                }
            }
            else if (event == EVENT_REACQUIRED) // Two rising beeps
            {
                if (event_time >= 0.3)
                    event = EVENT_NONE;
                else
                {
                    freq = event_time < 0.15 ? 900 : 1350;
                    wanted_gain = fmod(event_time, 0.15) < 0.11 ? 1 : 0;
                }
            }

            // Smooth edges, to avoid clicks
            gain += (wanted_gain - gain) * (std::min)(1.0, step / 0.004);

            phase = fmod(phase + 2 * M_PI * freq * step, 2 * M_PI);
            out[i] = int16_t(sin(phase) * gain * (std::max)(0.0f, (std::min)(1.0f, volume)) * 32000.0);

            time += step;
            event_time += step;
        }
    }

    SignalToneGenerator::Event SignalLossDetector::update(double time, bool locked)
    {
        if (locked == is_locked)
        {
            pending = false;
            return SignalToneGenerator::EVENT_NONE;
        }

        if (!pending)
        {
            pending = true;
            pending_since = time;
        }

        if (time - pending_since < (locked ? LOCK_DELAY : LOSS_DELAY))
            return SignalToneGenerator::EVENT_NONE;

        pending = false;
        is_locked = locked;

        if (locked)
        {
            bool first = !ever_locked;
            if (!first)
                total_lost += pending_since - lost_since;
            ever_locked = true;
            return first ? SignalToneGenerator::EVENT_NONE : SignalToneGenerator::EVENT_REACQUIRED;
        }
        else
        {
            lost_since = pending_since;
            losses++;
            return SignalToneGenerator::EVENT_LOST;
        }
    }

    SignalMonitor::SignalMonitor(std::string output_dir, std::string pipeline_name, std::vector<std::shared_ptr<ProcessingModule>> modules)
        : output_dir(output_dir), pipeline_name(pipeline_name), modules(modules)
    {
        should_run = true;
        thread = std::thread(&SignalMonitor::run, this);
    }

    SignalMonitor::~SignalMonitor() { stop(); }

    void SignalMonitor::stop()
    {
        should_run = false;
        if (thread.joinable())
            thread.join();
    }

    void SignalMonitor::setTrackingProvider(std::function<nlohmann::json()> provider)
    {
        std::lock_guard<std::mutex> lock(tracking_provider_mtx);
        tracking_provider = provider;
    }

    void SignalMonitor::run()
    {
        const int samplerate = 48000, chunk = samplerate / 50; // 20ms
        const double buffered = 0.15;                          // Audio kept ahead, in seconds
        const double alarm_repeat = 5, alarm_max_time = 60;    // Keep reminding the user for a while, but a pass has to end...
        const float snr_threshold = 3;                         // For pipelines with no lock status

        SignalToneGenerator generator;
        SignalLossDetector detector;

        std::shared_ptr<audio::AudioSink> sink;
        std::vector<float> received(chunk, 0);
        std::vector<int16_t> audio(chunk + 1, 0); // The resampler reads one sample over
        double audio_until = 0;

        std::ofstream log_file;
        double next_log = 0, next_alarm = 0, lost_at = 0;
        float peak_snr = 0;

        auto start_time = std::chrono::steady_clock::now();

        auto write_log = [&](float snr, std::string event)
        {
            if (!signal_monitor_settings.log)
                return;

            if (!log_file.is_open())
            {
                log_file.open(output_dir + "/signal_log.csv", std::ios::app);
                if (log_file.tellp() == std::streampos(0))
                    log_file << "time_utc,snr_db,peak_snr_db,locked,satellite,sat_az,sat_el,rotator_az,rotator_el,event\n";
            }

            auto number = [](double v, int decimals) -> std::string
            {
                if (!std::isfinite(v))
                    return "";
                char buf[64];
                snprintf(buf, sizeof(buf), "%.*f", decimals, v);
                return buf;
            };

            // Position, if the recorder is tracking something
            std::string satellite, position = ",,,";
            {
                std::lock_guard<std::mutex> lock(tracking_provider_mtx);
                if (tracking_provider)
                {
                    try
                    {
                        nlohmann::json s = tracking_provider();
                        satellite = s["object_name"].get<std::string>();
                        if (satellite == "None")
                            satellite = "";
                        else
                            position = number(s["sat_current_pos"]["az"], 2) + "," + number(s["sat_current_pos"]["el"], 2) + ",,";
                        if (s["rotator_engaged"].get<bool>())
                            position = position.substr(0, position.size() - 1) + number(s["rot_current_pos"]["az"], 2) + "," + number(s["rot_current_pos"]["el"], 2);
                    }
                    catch (std::exception &)
                    {
                    }
                }
            }
            for (char &c : satellite)
                if (c == ',' || c == '"' || c == '\n')
                    c = ' ';

            log_file << timestamp_to_string(getTime()) << "," << number(snr, 2) << "," << number(peak_snr, 2) << "," << (detector.isLocked() ? 1 : 0) << ","
                     << satellite << "," << position << "," << event << std::endl;
        };

        while (should_run)
        {
            double time = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time).count();

            // Get the current status. First SNR available (demodulator), last lock available (furthest decoder)
            float snr = NAN;
            int lock = -1;
            std::shared_ptr<ProcessingModule> demod;
            for (auto &module : modules)
            {
                if (std::isnan(snr))
                {
                    snr = module->live_snr;
                    if (!std::isnan(snr))
                        demod = module;
                }
                if (module->live_lock != -1)
                    lock = module->live_lock;
            }
            if (std::isfinite(snr))
                peak_snr = (std::max)(peak_snr, snr);

            auto event = detector.update(time, lock != -1 ? lock == 1 : (std::isfinite(snr) && snr >= snr_threshold));

            if (event == SignalToneGenerator::EVENT_LOST)
            {
                logger->warn("%s : Signal lost!", pipeline_name.c_str());
                write_log(snr, "LOST");
                lost_at = time;
                next_alarm = time + alarm_repeat;
            }
            else if (event == SignalToneGenerator::EVENT_REACQUIRED)
            {
                logger->info("%s : Signal is back", pipeline_name.c_str());
                write_log(snr, "REACQUIRED");
            }
            else if (time >= next_log)
                write_log(snr, "");

            if (time >= next_log)
                next_log = floor(time) + 1;

            // Audio
            int sound = signal_monitor_settings.sound;
            bool tone = sound == SignalMonitorSettings::SOUND_TONE, alarm = signal_monitor_settings.alarm;

            if ((sound || alarm) && !sink && !audio_in_use.exchange(true))
            {
                sink = audio::get_default_sink();
                sink->set_samplerate(samplerate);
                sink->start();
                audio_until = time;
            }
            else if (!sound && !alarm && sink)
            {
                sink->stop();
                sink.reset();
                audio_in_use = false;
            }

            // The actual signal, if wanted
            if (demod)
            {
                demod->audio_tap.setLocked(detector.isLocked());
                demod->audio_tap.setMode(!sink                                        ? SignalAudioTap::MODE_OFF
                                         : sound == SignalMonitorSettings::SOUND_RADIO ? SignalAudioTap::MODE_RADIO
                                         : sound == SignalMonitorSettings::SOUND_DATA  ? SignalAudioTap::MODE_DATA
                                                                                       : SignalAudioTap::MODE_OFF);
            }

            if (sink)
            {
                if (alarm)
                {
                    if (event != SignalToneGenerator::EVENT_NONE)
                        generator.notify(event);
                    else if (detector.wasEverLocked() && !detector.isLocked() && time >= next_alarm && time - lost_at < alarm_max_time)
                    {
                        generator.notify(SignalToneGenerator::EVENT_LOST);
                        next_alarm = time + alarm_repeat;
                    }
                }

                if (audio_until < time) // We got late
                    audio_until = time;
                while (audio_until < time + buffered)
                {
                    generator.generate(audio.data(), chunk, samplerate, tone, detector.isLocked(), snr, signal_monitor_settings.volume);
                    if (demod && (sound == SignalMonitorSettings::SOUND_RADIO || sound == SignalMonitorSettings::SOUND_DATA))
                    {
                        demod->audio_tap.read(received.data(), chunk);
                        const float volume = (std::max)(0.0f, (std::min)(1.0f, signal_monitor_settings.volume.load()));
                        for (int i = 0; i < chunk; i++)
                            audio[i] = int16_t((std::max)(-32000.0f, (std::min)(32000.0f, audio[i] + received[i] * volume * 32000.0f)));
                    }
                    audio[chunk] = audio[chunk - 1];
                    sink->push_samples(audio.data(), chunk);
                    audio_until += double(chunk) / samplerate;
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }

        if (sink)
        {
            sink->stop();
            sink.reset();
            audio_in_use = false;
        }

        double time = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time).count();
        if (detector.wasEverLocked())
            logger->info("%s : Signal was lost %d time(s), for %.1f seconds in total", pipeline_name.c_str(), detector.getLosses(), detector.getLostTime(time));
    }
}
