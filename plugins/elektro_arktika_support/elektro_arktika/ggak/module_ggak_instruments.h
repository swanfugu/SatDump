#pragma once

#include "common/image/text.h"
#include "core/module.h"
#include "ggak.h"
#include "skif.h"
#include "skl.h"
#include <atomic>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>

namespace elektro_arktika
{
    namespace ggak
    {
        /*
        Decodes the space weather instruments (GGAK) of ELEKTRO-L and ARKTIKA-M, both live and from a file.
        Currently SKL and SKIF. The scaling of the data is empirical, so values are only indicative!
        */
        class GGAKInstrumentsDecoderModule : public ProcessingModule
        {
        protected:
            struct Channel
            {
                std::string name;
                std::vector<double> time, value;
            };

            std::ifstream data_in;
            std::ofstream data_out, skl_csv, skif_csv;
            std::atomic<uint64_t> filesize{0}, progress{0};

            std::mutex data_mtx;
            std::vector<Channel> skl_channels, skif_channels;
            uint64_t frames_good = 0, frames_bad = 0, frames_skl = 0, frames_skif = 0;
            double last_time = 0;
            int selected_group = 0, selected_channel = 0;

            std::deque<uint16_t> last_counters; // To skip duplicates

            void processFrame(GGAKFrame &frm);
            void addValue(Channel &ch, double time, double value);
            void savePlots(std::vector<Channel> &channels, std::string title, std::string path);

        public:
            GGAKInstrumentsDecoderModule(std::string input_file, std::string output_file_hint, nlohmann::json parameters);
            ~GGAKInstrumentsDecoderModule();
            void process();
            void drawUI(bool window);
            std::vector<ModuleDataType> getInputTypes() { return {DATA_FILE, DATA_STREAM}; }
            std::vector<ModuleDataType> getOutputTypes() { return {DATA_FILE}; }

        public:
            static std::string getID();
            virtual std::string getIDM() { return getID(); };
            static std::vector<std::string> getParameters();
            static std::shared_ptr<ProcessingModule> getInstance(std::string input_file, std::string output_file_hint, nlohmann::json parameters);
        };
    } // namespace ggak
} // namespace elektro_arktika
