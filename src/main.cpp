#include <App.h>
#include <UI/ViewerWindow.h>
#include <CZ/Marco/MApp.h>
#include <CZ/Marco/MAppRequest.h>
#include <CZ/Core/CZTimer.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

using namespace CZ;

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h"))
        {
            printf("Usage: cz-retina [FILE…]\n\n"
                   "Shows and edits pictures (PNG, JPEG, WebP, BMP, ICO, SVG) and PDF documents.\n"
                   "Several files open in the same window. Without files, asks for them.\n"
                   "If it's already running, that one opens them (or just comes forward).\n");
            return 0;
        }

    MAppRequest request;

    for (int i = 1; i < argc; i++)
    {
        std::string arg { argv[i] };

        // file:// URIs (some launchers)
        if (arg.starts_with("file://"))
            arg = MFileChooser::UriToPath(arg);

        std::error_code ec;
        request.files.emplace_back(std::filesystem::absolute(arg, ec));
    }

    // Already running: that one opens them
    if (request.send("org.cuarzo.Retina"))
        return 0;

    auto app { MApp::Make() };

    if (!app)
        return 1;

    app->setAppId("org.cuarzo.Retina");
    RT::App::InitMenuBar();

    app->setRequestHandler(RT::App::Handle);
    RT::App::Handle(request);

    // For scripts and tests: commands run on the first window, a second apart ("zoom-in,markup")
    std::vector<std::string> commands;

    if (const char *list { getenv("RETINA_COMMANDS") })
        for (std::string rest { list }; !rest.empty(); )
        {
            const size_t comma { std::min(rest.find(','), rest.size()) };
            commands.emplace_back(rest.substr(0, comma));
            rest.erase(0, std::min(comma + 1, rest.size()));
        }

    CZTimer commandTimer;
    size_t next { 0 };
    commandTimer.setCallback([&](CZTimer *timer){
        if (next >= commands.size())
            return;

        if (auto *window { RT::App::FirstWindow() })
            window->command(commands[next]);

        if (++next < commands.size())
            timer->start(1000);
    });

    if (!commands.empty())
        commandTimer.start(1500);

    const int status { app->run() };
    RT::App::SaveLastPages(); // However it quit: the page turned just before too
    RT::App::Unload();
    return status;
}
