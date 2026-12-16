#include "module_ggak_instruments.h"
#include "common/image/io.h"
#include "common/utils.h"
#include "imgui/imgui.h"
#include "imgui/implot/implot.h"
#include "logger.h"
#include "resources.h"
#include <algorithm>
#include <cmath>
#include <iomanip>

#define GGAK_FRAME_SIZE 224

namespace elektro_arktika
{
    namespace ggak
    {
        static_assert(sizeof(GGAKFrame) == GGAK_FRAME_SIZE, "Invalid GGAK frame structure");

        GGAKInstrumentsDecoderModule::GGAKInstrumentsDecoderModule(std::string input_file, std::string output_file_hint, nlohmann::json parameters)
            : ProcessingModule(input_file, output_file_hint, parameters)
        {
            for (std::string name : {"Electrons > 0.15 and protons > 1.5 MeV", //
                                     "Electrons > 3 and protons > 7 MeV",      //
                                     "Electrons 3-6 MeV",                      //
                                     "Electrons 6-9 MeV",                      //
                                     "Electrons 8-15 MeV",                     //
                                     "Protons 9-20 MeV",                       //
                                     "Protons 20-40 MeV",                      //
                                     "Protons 40-110 MeV",                     //
                                     "Protons 110-300 MeV",                    //
                                     "Electrons > 0.6 and protons 1.6-200 MeV",
                                     "Protons > 100 MeV"})
                skl_channels.push_back({name, {}, {}});

            for (int i = 1; i <= 3; i++)
                skif_channels.push_back({"Channel " + std::to_string(i), {}, {}});
            for (int i = 1; i <= 10; i++)
                skif_channels.push_back({"Electron spectrum " + std::to_string(i), {}, {}});
            for (int i = 1; i <= 10; i++)
                skif_channels.push_back({"Proton spectrum " + std::to_string(i), {}, {}});
        }

        GGAKInstrumentsDecoderModule::~GGAKInstrumentsDecoderModule() {}

        void GGAKInstrumentsDecoderModule::addValue(Channel &ch, double time, double value)
        {
            ch.time.push_back(time);
            ch.value.push_back(value);
        }

        void GGAKInstrumentsDecoderModule::processFrame(GGAKFrame &frm)
        {
            std::lock_guard<std::mutex> lock(data_mtx);

            if (!checkCRC(&frm))
            {
                frames_bad++;
                return;
            }
            frames_good++;

            // Filler
            if (frm.id == 119)
                return;

            // Skip repeated frames
            uint16_t counter = frm.master_counter;
            if (std::find(last_counters.begin(), last_counters.end(), counter) != last_counters.end())
                return;
            last_counters.push_back(counter);
            if (last_counters.size() > 64)
                last_counters.pop_front();

            if (frm.id == 48)
            {
                frames_skl++;
                for (auto &rec : parseSKLRecord(&frm))
                {
                    skl_csv << timestamp_to_string(rec.time);
                    for (int i = 0, c = 0; i < 12; i++)
                    {
                        if (i == 10) // Not transmitted
                            continue;
                        addValue(skl_channels[c++], rec.time, rec.dat[i]);
                        skl_csv << "," << rec.dat[i];
                    }
                    skl_csv << "\n";
                    last_time = rec.time;
                }
                skl_csv.flush();
            }
            else if (frm.id == 32)
            {
                frames_skif++;
                for (auto &rec : parseSKIFRecord(&frm))
                {
                    if (rec.type >= (int)skif_channels.size()) // Unknown
                        continue;
                    addValue(skif_channels[rec.type], rec.time, rec.val);
                    skif_csv << timestamp_to_string(rec.time) << "," << skif_channels[rec.type].name << "," << rec.val << "\n";
                    last_time = rec.time;
                }
                skif_csv.flush();
            }
        }

        void GGAKInstrumentsDecoderModule::process()
        {
            std::string directory = d_output_file_hint.substr(0, d_output_file_hint.rfind('/')) + "/";

            if (input_data_type == DATA_FILE)
            {
                filesize = getFilesize(d_input_file);
                data_in = std::ifstream(d_input_file, std::ios::binary);
                logger->info("Using input frames " + d_input_file);
            }
            else // Otherwise, the frames would be lost
                data_out = std::ofstream(d_output_file_hint + ".cadu", std::ios::binary);
            logger->info("Decoding to " + directory);

            skl_csv.open(directory + "ggak_skl.csv");
            skl_csv << "time_utc";
            for (auto &ch : skl_channels)
                skl_csv << "," << ch.name;
            skl_csv << "\n";
            skif_csv.open(directory + "ggak_skif.csv");
            skif_csv << "time_utc,channel,value\n";

            time_t lastTime = 0;
            GGAKFrame frm;

            while (input_data_type == DATA_FILE ? !data_in.eof() : input_active.load())
            {
                if (input_data_type == DATA_FILE)
                {
                    data_in.read((char *)&frm, GGAK_FRAME_SIZE);
                    if (data_in.gcount() != GGAK_FRAME_SIZE)
                        break;
                    progress = data_in.tellg();
                }
                else
                {
                    input_fifo->read((uint8_t *)&frm, GGAK_FRAME_SIZE);
                    if (!input_active) // Was stopped while waiting
                        break;
                    data_out.write((char *)&frm, GGAK_FRAME_SIZE);
                    data_out.flush(); // Only 3 frames per second, so don't wait
                }

                processFrame(frm);

                module_stats["frames"] = frames_good;
                module_stats["bad_frames"] = frames_bad;
                module_stats["last_time"] = last_time;

                if (time(NULL) % 10 == 0 && lastTime != time(NULL))
                {
                    lastTime = time(NULL);
                    logger->info("GGAK frames : %d, bad : %d", (int)frames_good, (int)frames_bad);
                }
            }

            data_in.close();
            data_out.close();
            skl_csv.close();
            skif_csv.close();

            logger->info("----------- GGAK");
            logger->info("Frames : %d good, %d bad. SKL : %d, SKIF : %d", (int)frames_good, (int)frames_bad, (int)frames_skl, (int)frames_skif);

            if (frames_skl > 0)
                savePlots(skl_channels, "GGAK SKL", directory + "GGAK_SKL");
            if (frames_skif > 0)
                savePlots(skif_channels, "GGAK SKIF", directory + "GGAK_SKIF");
        }

        // Log scale if the values are spread enough
        static bool wants_log(const std::vector<double> &v)
        {
            auto mm = std::minmax_element(v.begin(), v.end());
            return v.size() > 0 && *mm.first > 0 && *mm.second / *mm.first > 20;
        }

        void GGAKInstrumentsDecoderModule::savePlots(std::vector<Channel> &channels, std::string title, std::string path)
        {
            const int columns = 3, cell_w = 560, cell_h = 220, header = 50;
            const int left = 85, right = 15, top = 30, bottom = 25;
            const int rows = (channels.size() + columns - 1) / columns;

            std::vector<double> white = {1, 1, 1}, grey = {0.35, 0.35, 0.35}, text = {0.8, 0.8, 0.8}, line = {0.3, 0.75, 1};

            double start = INFINITY, end = -INFINITY;
            for (auto &ch : channels)
                for (double t : ch.time)
                    start = (std::min)(start, t), end = (std::max)(end, t);
            double duration = (std::max)(1.0, end - start);

            image::TextDrawer drawer;
            drawer.init_font(resources::getResourcePath("fonts/font.ttf"));

            image::Image img(8, cell_w * columns, header + cell_h * rows, 3);
            img.fill(0);
            drawer.draw_text(img, 15, 12, white, 26, title + "   " + timestamp_to_string(start) + " to " + timestamp_to_string(end) + " UTC   (indicative values)");

            auto number = [](double v) -> std::string
            {
                char buf[32];
                snprintf(buf, sizeof(buf), v != 0 && (fabs(v) >= 1e5 || fabs(v) < 1e-2) ? "%.2e" : "%.6g", v);
                return buf;
            };

            for (int c = 0; c < (int)channels.size(); c++)
            {
                auto &ch = channels[c];
                int x0 = (c % columns) * cell_w + left, x1 = (c % columns + 1) * cell_w - right;
                int y0 = header + (c / columns) * cell_h + top, y1 = header + (c / columns + 1) * cell_h - bottom;

                drawer.draw_text(img, x0, y0 - 22, white, 17, ch.name);
                img.draw_rectangle(x0, y0, x1, y1, grey, false);
                if (ch.value.size() == 0)
                {
                    drawer.draw_text(img, x0 + 10, y0 + 10, text, 15, "No data");
                    continue;
                }

                bool log_scale = wants_log(ch.value);
                auto mm = std::minmax_element(ch.value.begin(), ch.value.end());
                double min = *mm.first, max = *mm.second;
                drawer.draw_text(img, x0 - left + 5, y0 - 4, text, 14, number(max));
                if (max != min)
                    drawer.draw_text(img, x0 - left + 5, y1 - 12, text, 14, number(min));
                drawer.draw_text(img, x0, y1 + 5, text, 13, timestamp_to_string(start).substr(11, 8));
                drawer.draw_text(img, x1 - 60, y1 + 5, text, 13, timestamp_to_string(end).substr(11, 8));

                auto scale = [&](double v) { return log_scale ? log10(v) : v; };
                double smin = scale(min), range = scale(max) - scale(min);

                int lx = 0, ly = 0;
                for (size_t i = 0; i < ch.value.size(); i++)
                {
                    int x = x0 + 1 + (ch.time[i] - start) / duration * (x1 - x0 - 2);
                    int y = range > 0 ? y1 - 3 - (scale(ch.value[i]) - smin) / range * (y1 - y0 - 6) : (y0 + y1) / 2;
                    bool gap = i == 0 || ch.time[i] - ch.time[i - 1] > 45 || ch.time[i] < ch.time[i - 1]; // Don't draw over lost data
                    img.draw_line(gap ? x : lx, gap ? y : ly, x, y, line);
                    lx = x, ly = y;
                }
            }

            image::save_img(img, path);
        }

        void GGAKInstrumentsDecoderModule::drawUI(bool window)
        {
            ImGui::Begin("ELEKTRO / ARKTIKA GGAK", NULL, window ? 0 : NOWINDOW_FLAGS);

            {
                std::lock_guard<std::mutex> lock(data_mtx);

                ImGui::Text("Frames : ");
                ImGui::SameLine();
                ImGui::TextColored(style::theme.green, "%llu", (unsigned long long)frames_good);
                ImGui::SameLine();
                ImGui::Text("  Bad : ");
                ImGui::SameLine();
                ImGui::TextColored(frames_bad > 0 ? style::theme.orange : style::theme.green, "%llu", (unsigned long long)frames_bad);
                ImGui::SameLine();
                ImGui::Text("  Last data : ");
                ImGui::SameLine();
                ImGui::TextColored(style::theme.yellow, "%s", last_time == 0 ? "None yet" : timestamp_to_string(last_time).c_str());

                if (ImGui::RadioButton("SKL", selected_group == 0))
                    selected_group = selected_channel = 0;
                ImGui::SameLine();
                if (ImGui::RadioButton("SKIF", selected_group == 1))
                    selected_group = 1, selected_channel = 0;
                ImGui::SameLine();

                auto &channels = selected_group == 0 ? skl_channels : skif_channels;
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
                if (ImGui::BeginCombo("##ggakchannel", channels[selected_channel].name.c_str()))
                {
                    for (int i = 0; i < (int)channels.size(); i++)
                        if (ImGui::Selectable(channels[i].name.c_str(), selected_channel == i))
                            selected_channel = i;
                    ImGui::EndCombo();
                }

                auto &ch = channels[selected_channel];
                ImGui::Text("Latest : ");
                ImGui::SameLine();
                ImGui::TextColored(style::theme.green, "%s", ch.value.size() > 0 ? std::to_string(ch.value.back()).c_str() : "-");
                ImGui::SameLine();
                ImGui::TextDisabled("(indicative)");

                // A SKL or SKIF frame only comes every ~14 seconds
                float height = (std::max)(160 * ui_scale, ImGui::GetContentRegionAvail().y - (streamingInput ? 0 : 30 * ui_scale));
                if (ImPlot::BeginPlot("##ggakplot", ImVec2(ImGui::GetContentRegionAvail().x, height), ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText))
                {
                    ImPlot::SetupAxes(nullptr, nullptr, ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
                    ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);
                    if (wants_log(ch.value))
                        ImPlot::SetupAxisScale(ImAxis_Y1, ImPlotScale_Log10);

                    // Keep it light even after days of data
                    int stride = ch.time.size() / 5000 + 1;
                    ImPlot::PlotLine(ch.name.c_str(), ch.time.data(), ch.value.data(), ch.time.size() / stride, 0, 0, stride * sizeof(double));
                    ImPlot::EndPlot();
                }
            }

            if (!streamingInput)
                ImGui::ProgressBar((double)progress / (double)filesize, ImVec2(ImGui::GetContentRegionAvail().x, 20 * ui_scale));

            ImGui::End();
        }

        std::string GGAKInstrumentsDecoderModule::getID() { return "elektro_arktika_ggak_instruments"; }

        std::vector<std::string> GGAKInstrumentsDecoderModule::getParameters() { return {}; }

        std::shared_ptr<ProcessingModule> GGAKInstrumentsDecoderModule::getInstance(std::string input_file, std::string output_file_hint, nlohmann::json parameters)
        {
            return std::make_shared<GGAKInstrumentsDecoderModule>(input_file, output_file_hint, parameters);
        }
    } // namespace ggak
} // namespace elektro_arktika
