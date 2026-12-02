// Generate the project and resume state for the USB smoke test.
#include "model/Project.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <cstdio>
#include <filesystem>
#include <string>

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::fputs("usage: usb-smoke-project <data directory>\n", stderr);
        return 2;
    }

    namespace fs = std::filesystem;
    namespace store = services::store;
    const fs::path system = fs::path(argv[1]) / "System";
    fs::create_directories(system);

    auto project = model::newProject();
    for (std::size_t track = 0; track < project->scenes[0].tracks.size(); ++track)
    {
        const auto name = "pad-" + std::to_string(track + 1) + ".wav";
        project->samples.push_back({name, "$Lib/Samples/" + name, name, {}});
        project->scenes[0].tracks[track].playback.sample = name;
    }

    store::Resume resume({system, system / "autosave"});
    const auto record = resume.markLoaded("/root/data/freesp16/Projects/USB smoke.sixteen", {});
    if (! record)
    {
        std::fprintf(stderr, "%s\n", record.error().message.c_str());
        return 1;
    }
    const auto saved = store::saveBundle(*project, resume.copyBundle());
    if (! saved)
    {
        std::fprintf(stderr, "%s\n", saved.error().message.c_str());
        return 1;
    }
}
