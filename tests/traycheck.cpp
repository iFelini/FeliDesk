// Checks the icon beside the clock of the Linux version: plays the panel of a desktop on a session bus of
// its own (run it under dbus-run-session, with a display), starts FeliDesk, takes its icon, reads the icon
// and the menu as a panel would, opens the window with a click and ends the program from the menu.
//
//   dbus-run-session -- felidesk_traycheck /path/to/felidesk /path/to/felidesk_guicheck DATA_FOLDER
#include <gio/gio.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {
int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what) {
    ++gChecks;
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) ++gFailures;
}

std::string gItem;  // the bus name of the program that offered an icon

constexpr const char* kXml = R"(<node><interface name="org.kde.StatusNotifierWatcher">
 <method name="RegisterStatusNotifierItem"><arg type="s" direction="in"/></method>
 <property name="IsStatusNotifierHostRegistered" type="b" access="read"/>
</interface></node>)";

void call(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* in, GDBusMethodInvocation* reply, gpointer) {
    const gchar* name = nullptr;
    g_variant_get(in, "(&s)", &name);
    gItem = name;
    g_dbus_method_invocation_return_value(reply, nullptr);
}
GVariant* get(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GError**, gpointer) {
    return g_variant_new_boolean(TRUE);
}

template <class F>
bool waitFor(F&& done, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        while (g_main_context_iteration(nullptr, FALSE)) {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return true;
}

GVariant* ask(GDBusConnection* bus, const char* path, const char* interface, const char* method, GVariant* parameters) {
    GError* error = nullptr;
    GVariant* out = g_dbus_connection_call_sync(bus, gItem.c_str(), path, interface, method, parameters, nullptr,
                                                G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &error);
    if (!out) {
        std::printf("    %s: %s\n", method, error ? error->message : "no answer");
        g_clear_error(&error);
    }
    return out;
}

GVariant* property(GDBusConnection* bus, const char* name) {
    GVariant* out = ask(bus, "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get",
                        g_variant_new("(ss)", "org.kde.StatusNotifierItem", name));
    if (!out) return nullptr;
    GVariant* value = nullptr;
    g_variant_get(out, "(v)", &value);
    g_variant_unref(out);
    return value;
}

pid_t run(const std::vector<std::string>& arguments) {
    std::vector<std::string> copy = arguments;
    std::vector<char*> argv;
    for (auto& a : copy) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    return posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ) == 0 ? pid : 0;
}

// the exit code of a program, or -1 if it has not ended within `ms`
int ended(pid_t pid, int ms) {
    int status = 0;
    if (!waitFor([&] { return waitpid(pid, &status, WNOHANG) == pid; }, ms)) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::puts("uso: traycheck FELIDESK GUICHECK DATA_FOLDER");
        return 2;
    }
    GError* error = nullptr;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus) {
        std::printf("no session bus: %s\n", error ? error->message : "?");
        return 2;
    }
    GDBusNodeInfo* info = g_dbus_node_info_new_for_xml(kXml, nullptr);
    static const GDBusInterfaceVTable table = {call, get, nullptr, {}};
    g_dbus_connection_register_object(bus, "/StatusNotifierWatcher", info->interfaces[0], &table, nullptr, nullptr, nullptr);
    bool owned = false;
    g_bus_own_name_on_connection(bus, "org.kde.StatusNotifierWatcher", G_BUS_NAME_OWNER_FLAGS_NONE,
                                 [](GDBusConnection*, const gchar*, gpointer d) { *static_cast<bool*>(d) = true; }, nullptr, &owned,
                                 nullptr);
    check(waitFor([&] { return owned; }, 3000), "the panel of the test is on the bus");

    const pid_t program = run({argv[1], "--data", argv[3], "--minimized"});
    check(program > 0 && waitFor([] { return !gItem.empty(); }, 15000), "the program offers its icon to the panel");
    if (!gItem.empty()) {
        GVariant* id = property(bus, "Id");
        check(id && std::string(g_variant_get_string(id, nullptr)) == "felidesk", "the icon says whose it is");
        GVariant* pictures = property(bus, "IconPixmap");
        gsize bytes = 0;
        if (pictures && g_variant_n_children(pictures) > 0) {
            GVariant* first = g_variant_get_child_value(pictures, 0);
            GVariant* data = g_variant_get_child_value(first, 2);
            bytes = g_variant_get_size(data);
            g_variant_unref(data);
            g_variant_unref(first);
        }
        check(bytes >= 22 * 22 * 4, "the icon has a picture");
        GVariant* layout = ask(bus, "/MenuBar", "com.canonical.dbusmenu", "GetLayout",
                               g_variant_new("(ii@as)", 0, -1, g_variant_new_strv(nullptr, 0)));
        std::string printed;
        if (layout) {
            gchar* text = g_variant_print(layout, FALSE);
            printed = text;
            g_free(text);
        }
        std::printf("    menu: %s\n", printed.c_str());
        check(printed.find("Open FeliDesk") != std::string::npos && printed.find("Quit") != std::string::npos,
              "the menu has its lines");
        const std::string find = std::string(argv[2]) + " wait FeliDesk ";
        check(std::system((find + "1 >/dev/null 2>&1").c_str()) != 0, "started minimised, no window is shown");
        GVariant* clicked = ask(bus, "/StatusNotifierItem", "org.kde.StatusNotifierItem", "Activate", g_variant_new("(ii)", 0, 0));
        check(clicked && std::system((find + "8 >/dev/null").c_str()) == 0, "a click on the icon opens the window");
        GVariant* quit = ask(bus, "/MenuBar", "com.canonical.dbusmenu", "Event",
                             g_variant_new("(isvu)", 3, "clicked", g_variant_new_int32(0), 0u));
        check(quit && ended(program, 10000) == 0, "the last line of the menu ends the program");
    }
    if (program > 0 && waitpid(program, nullptr, WNOHANG) == 0) {
        kill(program, SIGKILL);
        waitpid(program, nullptr, 0);
    }
    std::printf("%d checks, %d failures\n", gChecks, gFailures);
    return gFailures ? 1 : 0;
}
