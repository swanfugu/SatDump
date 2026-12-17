#pragma once

#include "dll_export.h"
#include "nlohmann/json.hpp"
#include <atomic>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class ProcessingModule;

namespace satdump
{
    // Settings, shared by all live pipelines. Can be changed at any time
    struct SignalMonitorSettings
    {
        enum Sound
        {
            SOUND_OFF,
            SOUND_TONE,  // Tone following the SNR, to aim by ear
            SOUND_RADIO, // The actual signal, see SignalAudioTap
            SOUND_DATA,
            SOUND_COUNT,
        };

        std::atomic<int> sound{SOUND_OFF};
        std::atomic<bool> alarm{false}; // Alarm when the signal is lost
        std::atomic<bool> log{true};    // Write signal_log.csv in the output folder
        std::atomic<float> volume{0.3};

        static int soundFromName(std::string name); // SOUND_OFF if it does not exist

        void load();
        void save();
    };

    SATDUMP_DLL extern SignalMonitorSettings signal_monitor_settings;

    // Generates the tone and alarm. Separate from the rest so it does not depend on an audio device
    class SignalToneGenerator
    {
    public:
        enum Event
        {
            EVENT_NONE,
            EVENT_LOST,
            EVENT_REACQUIRED,
        };

        // Pitch doubles every 5dB, from 0 to 20dB
        static float snrToFrequency(float snr);

        void notify(Event e);
        void generate(int16_t *out, int nsamples, int samplerate, bool tone, bool locked, float snr, float volume);

    private:
        double phase = 0;
        double gain = 0;
        double frequency = 0;
        double time = 0;
        Event event = EVENT_NONE;
        double event_time = 0;
    };

    // Debounces the lock status, and keeps track of losses
    class SignalLossDetector
    {
    public:
        const double LOCK_DELAY = 0.5, LOSS_DELAY = 1.0; // In seconds

        // Returns what happened, if anything
        SignalToneGenerator::Event update(double time, bool locked);

        bool isLocked() { return is_locked; }
        bool wasEverLocked() { return ever_locked; }
        int getLosses() { return losses; }
        double getLostTime(double time) { return total_lost + ((ever_locked && !is_locked) ? time - lost_since : 0); }

    private:
        bool is_locked = false, ever_locked = false, pending = false;
        double pending_since = 0, lost_since = 0, total_lost = 0;
        int losses = 0;
    };

    /*
    Watches the modules of a live pipeline, to let the user know about the signal
    without having to look at the screen, and to log it for later.
    */
    class SignalMonitor
    {
    private:
        const std::string output_dir;
        const std::string pipeline_name;
        std::vector<std::shared_ptr<ProcessingModule>> modules;

        std::thread thread;
        std::atomic<bool> should_run{false};
        void run();

    public:
        SignalMonitor(std::string output_dir, std::string pipeline_name, std::vector<std::shared_ptr<ProcessingModule>> modules);
        ~SignalMonitor();
        void stop();

        // Antenna tracking status, as returned by ObjectTracker::getStatus(). Set to nullptr to clear
        static void setTrackingProvider(std::function<nlohmann::json()> provider);
    };
}
