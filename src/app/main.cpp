#include "App.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

// Options are for "open with" / scripting; the --screenshot family is a
// hidden debug aid (renders off-screen, writes a PNG, exits).
bool parse_args(int argc, char** argv, LaunchOptions& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&](std::string& out) {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        std::string v;
        if (a == "--open" && next(v)) {
            o.open_path = v;
        } else if (a == "--session" && next(v)) {
            o.session_path = v;
        } else if (a == "--transcript" && next(v)) {
            o.transcript_path = v;
        } else if (a == "--sync") {
            while (i + 1 < argc && std::strncmp(argv[i + 1], "--", 2) != 0) o.sync_paths.push_back(argv[++i]);
        } else if (a == "--analyze") {
            o.analyze = true;
        } else if (a == "--polish") {
            o.polish = true;
        } else if (a == "--fillers") {
            o.fillers = true;
        } else if (a == "--tab" && next(v)) {
            o.tab = v;
        } else if (a == "--select" && next(v)) {
            o.select_marker = std::atoi(v.c_str());
        } else if (a == "--mp3-dialog") {
            o.mp3_dialog = true;
        } else if (a == "--screenshot" && next(v)) {
            o.screenshot_path = v;
        } else if (a == "--size" && next(v)) {
            int w = 0, h = 0;
            if (std::sscanf(v.c_str(), "%dx%d", &w, &h) == 2 && w >= 320 && h >= 240) {
                o.width = w;
                o.height = h;
            }
        } else if (a == "--scale" && next(v)) {
            o.scale = static_cast<float>(std::atof(v.c_str()));
        } else if (!a.empty() && a[0] != '-' && o.open_path.empty()) {
            o.open_path = a;  // "open with"
        } else {
            std::fprintf(stderr, "Unknown or incomplete option: %s\n", a.c_str());
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    LaunchOptions options;
    if (!parse_args(argc, argv, options)) {
        return 2;
    }
    App app(options);
    if (!app.init()) {
        return 1;
    }
    app.run();
    app.shutdown();
    return 0;
}
