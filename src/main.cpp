#include <iostream>
#include <cstring>
#include <string_view>
#include "platform_target.h"
#include "memory_budget.h"

#if defined(SPX3_HAS_X11)
#include <X11/Xlib.h>
#include <X11/Xutil.h>

namespace {
bool RunLinuxGui(bool smokeTest) {
    Display* display = XOpenDisplay(nullptr);
    if (!display) return false;

    const int screen = DefaultScreen(display);
    const Window window = XCreateSimpleWindow(
        display, RootWindow(display, screen), 80, 80, 720, 420, 1,
        BlackPixel(display, screen), WhitePixel(display, screen));
    XStoreName(display, window, "SPX3 - PlayStation 3 emulator");
    XSelectInput(display, window, ExposureMask | KeyPressMask | StructureNotifyMask);

    Atom wmDelete = XInternAtom(display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display, window, &wmDelete, 1);
    XMapWindow(display, window);
    XFlush(display);

    if (smokeTest) {
        XSync(display, False);
        XDestroyWindow(display, window);
        XCloseDisplay(display);
        return true;
    }

    bool running = true;
    while (running) {
        XEvent event{};
        XNextEvent(display, &event);
        if (event.type == Expose) {
            GC gc = DefaultGC(display, screen);
            XSetForeground(display, gc, BlackPixel(display, screen));
            const auto drawLine = [&](int y, const char* message) {
                XDrawString(display, window, gc, 28, y, message, static_cast<int>(std::strlen(message)));
            };
            drawLine(42, "SPX3 - Experimental PlayStation 3 emulator");
            drawLine(92, "Linux x64 graphical frontend");
            drawLine(142, "Status: development build");
            drawLine(182, "Game execution is not yet available in this frontend.");
            drawLine(232, "This window is a frontend foundation, not proof of game compatibility.");
            drawLine(292, "Press Q or Esc to close.");
        } else if (event.type == ClientMessage &&
                   static_cast<Atom>(event.xclient.data.l[0]) == wmDelete) {
            running = false;
        } else if (event.type == KeyPress) {
            char key[8]{};
            KeySym symbol{};
            XLookupString(&event.xkey, key, sizeof(key), &symbol, nullptr);
            if (symbol == XK_q || symbol == XK_Q || symbol == XK_Escape) running = false;
        }
    }

    XDestroyWindow(display, window);
    XCloseDisplay(display);
    return true;
}
}
#endif

int main(int argc, char** argv) {
    using namespace spx3;
    if (argc > 1 && std::string_view(argv[1]) == "--version") {
        std::cout << "SPX3 0.1b\n";
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--platform") {
        std::cout << "OS: " << platform::OperatingSystemName(platform::kOperatingSystem) << '\n';
        std::cout << "CPU: " << platform::CpuArchitectureName(platform::kCpuArchitecture) << '\n';
        std::cout << "AVX baseline required: no\n";
        std::cout << "Tracked memory policy: " << (memory::kDefaultWorkingSetBudgetBytes / (1024U * 1024U)) << " MiB\n";
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--help") {
        std::cout << "SPX3 experimental PS3 emulator\n"
                     "Usage: spx3 [--help|--version|--platform|--gui|--gui-smoke-test]\n";
        return 0;
    }
#if defined(SPX3_HAS_X11)
    if ((argc <= 1 || std::string_view(argv[1]) == "--gui")) {
        if (RunLinuxGui(false)) return 0;
        std::cerr << "SPX3: no X11 display available; using terminal fallback.\n";
    } else if (std::string_view(argv[1]) == "--gui-smoke-test") {
        if (!RunLinuxGui(true)) {
            std::cerr << "SPX3: graphical smoke test could not open an X11 display.\n";
            return 1;
        }
        std::cout << "SPX3 X11 GUI initialization: OK\n";
        return 0;
    }
#else
    if (argc > 1 && std::string_view(argv[1]) == "--gui-smoke-test") {
        std::cerr << "SPX3: this build has no X11 development support.\n";
        return 2;
    }
#endif
    std::cout << "SPX3 - PlayStation 3 emulator project\n";
    std::cout << "Target: " << platform::OperatingSystemName(platform::kOperatingSystem)
              << " / " << platform::CpuArchitectureName(platform::kCpuArchitecture) << '\n';
    std::cout << "Status: development build; commercial game execution is not yet validated.\n";
    return 0;
}
