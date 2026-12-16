#include "core/config.h"
#include "core/plugin.h"
#include "logger.h"
#include "sdrplay_sdr.h"

#ifdef SDRPLAY_LIB_PATH
std::string sdrplay_api_path = SDRPLAY_LIB_PATH;
#else
std::string sdrplay_api_path = "libsdrplay_api.so";
#endif

class SDRPlaySDRSupport : public satdump::Plugin
{
public:
    std::string getID()
    {
        return "sdrplay_sdr_support";
    }

    void init()
    {
        satdump::eventBus->register_handler<dsp::RegisterDSPSampleSourcesEvent>(registerSources);
    }

    static void registerSources(const dsp::RegisterDSPSampleSourcesEvent &evt)
    {
        evt.dsp_sources_registry.insert({SDRPlaySource::getID(), {SDRPlaySource::getInstance, SDRPlaySource::getAvailableSources}});
    }
};

PLUGIN_LOADER(SDRPlaySDRSupport)
