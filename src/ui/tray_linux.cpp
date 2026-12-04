#include "ui/tray_linux.h"

#ifdef FD_WITH_TRAY
#include <cairo.h>
#include <gio/gio.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>
#include <vector>

#include "core/log.h"

namespace fd::ui {

namespace {
constexpr const char* kItemPath = "/StatusNotifierItem";
constexpr const char* kMenuPath = "/MenuBar";
constexpr const char* kWatcher = "org.kde.StatusNotifierWatcher";
constexpr int kOpen = 1, kSeparator = 2, kQuit = 3;

constexpr const char* kXml = R"xml(<node>
 <interface name="org.kde.StatusNotifierItem">
  <property name="Category" type="s" access="read"/>
  <property name="Id" type="s" access="read"/>
  <property name="Title" type="s" access="read"/>
  <property name="Status" type="s" access="read"/>
  <property name="WindowId" type="i" access="read"/>
  <property name="IconName" type="s" access="read"/>
  <property name="IconPixmap" type="a(iiay)" access="read"/>
  <property name="ToolTip" type="(sa(iiay)ss)" access="read"/>
  <property name="ItemIsMenu" type="b" access="read"/>
  <property name="Menu" type="o" access="read"/>
  <method name="Activate"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
  <method name="SecondaryActivate"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
  <method name="ContextMenu"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
  <method name="Scroll"><arg type="i" direction="in"/><arg type="s" direction="in"/></method>
 </interface>
 <interface name="com.canonical.dbusmenu">
  <property name="Version" type="u" access="read"/>
  <property name="TextDirection" type="s" access="read"/>
  <property name="Status" type="s" access="read"/>
  <property name="IconThemePath" type="as" access="read"/>
  <method name="GetLayout"><arg type="i" direction="in"/><arg type="i" direction="in"/><arg type="as" direction="in"/>
   <arg type="u" direction="out"/><arg type="(ia{sv}av)" direction="out"/></method>
  <method name="GetGroupProperties"><arg type="ai" direction="in"/><arg type="as" direction="in"/><arg type="a(ia{sv})" direction="out"/></method>
  <method name="GetProperty"><arg type="i" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="out"/></method>
  <method name="Event"><arg type="i" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="in"/><arg type="u" direction="in"/></method>
  <method name="EventGroup"><arg type="a(isvu)" direction="in"/><arg type="ai" direction="out"/></method>
  <method name="AboutToShow"><arg type="i" direction="in"/><arg type="b" direction="out"/></method>
  <method name="AboutToShowGroup"><arg type="ai" direction="in"/><arg type="ai" direction="out"/><arg type="ai" direction="out"/></method>
 </interface>
</node>)xml";

// The picture of a PNG file at `size` pixels, as the notifier wants it: ARGB, most significant byte first
std::vector<uint8_t> pixmap(const fs::path& file, int size) {
    cairo_surface_t* source = cairo_image_surface_create_from_png(file.c_str());
    if (cairo_surface_status(source) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(source);
        return {};
    }
    const int w = cairo_image_surface_get_width(source), h = cairo_image_surface_get_height(source);
    cairo_surface_t* small = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    cairo_t* cr = cairo_create(small);
    cairo_scale(cr, static_cast<double>(size) / w, static_cast<double>(size) / h);
    cairo_set_source_surface(cr, source, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(small);
    std::vector<uint8_t> out;
    const uint8_t* data = cairo_image_surface_get_data(small);
    const int stride = cairo_image_surface_get_stride(small);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const uint32_t p = reinterpret_cast<const uint32_t*>(data + y * stride)[x];
            const uint32_t a = p >> 24;
            auto plain = [a](uint32_t v) { return static_cast<uint8_t>(a ? std::min<uint32_t>(255, v * 255 / a) : 0); };
            out.push_back(static_cast<uint8_t>(a));
            out.push_back(plain((p >> 16) & 255));
            out.push_back(plain((p >> 8) & 255));
            out.push_back(plain(p & 255));
        }
    cairo_surface_destroy(small);
    cairo_surface_destroy(source);
    return out;
}
}  // namespace

struct Tray::Impl {
    TrayOptions options;
    std::vector<std::pair<int, std::vector<uint8_t>>> pictures;
    GMainContext* context = nullptr;
    GMainLoop* loop = nullptr;
    GDBusConnection* bus = nullptr;
    GDBusNodeInfo* info = nullptr;
    guint objects[2] = {0, 0}, owned = 0, watched = 0;
    std::string name;
    std::atomic<bool> shown{false};
    std::thread thread;

    GVariant* pixmaps() const {
        GVariantBuilder all;
        g_variant_builder_init(&all, G_VARIANT_TYPE("a(iiay)"));
        for (const auto& [size, bytes] : pictures)
            g_variant_builder_add(&all, "(ii@ay)", size, size,
                                  g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, bytes.data(), bytes.size(), 1));
        return g_variant_builder_end(&all);
    }

    // the properties of a line of the menu
    GVariant* properties(int id) const {
        GVariantBuilder p;
        g_variant_builder_init(&p, G_VARIANT_TYPE("a{sv}"));
        if (id == 0) g_variant_builder_add(&p, "{sv}", "children-display", g_variant_new_string("submenu"));
        if (id == kOpen) g_variant_builder_add(&p, "{sv}", "label", g_variant_new_string(options.open.c_str()));
        if (id == kQuit) g_variant_builder_add(&p, "{sv}", "label", g_variant_new_string(options.quit.c_str()));
        if (id == kSeparator) g_variant_builder_add(&p, "{sv}", "type", g_variant_new_string("separator"));
        return g_variant_builder_end(&p);
    }

    GVariant* line(int id, bool children) const {
        GVariantBuilder below;
        g_variant_builder_init(&below, G_VARIANT_TYPE("av"));
        if (id == 0 && children)
            for (int child : {kOpen, kSeparator, kQuit}) g_variant_builder_add(&below, "v", line(child, false));
        return g_variant_new("(i@a{sv}@av)", id, properties(id), g_variant_builder_end(&below));
    }

    void clicked(int id) const {
        if (id == kOpen && options.onOpen) options.onOpen();
        if (id == kQuit && options.onQuit) options.onQuit();
    }

    static void call(GDBusConnection*, const gchar*, const gchar*, const gchar* interface, const gchar* method, GVariant* in,
                     GDBusMethodInvocation* reply, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        const std::string m = method;
        if (std::string(interface) == "org.kde.StatusNotifierItem") {
            if ((m == "Activate" || m == "SecondaryActivate") && self->options.onOpen) self->options.onOpen();
            g_dbus_method_invocation_return_value(reply, nullptr);
            return;
        }
        if (m == "GetLayout") {
            gint32 parent = 0, depth = 0;
            g_variant_get_child(in, 0, "i", &parent);
            g_variant_get_child(in, 1, "i", &depth);
            g_dbus_method_invocation_return_value(reply, g_variant_new("(u@(ia{sv}av))", 1u, self->line(parent, depth != 0)));
        } else if (m == "GetGroupProperties") {
            GVariant* ids = g_variant_get_child_value(in, 0);
            GVariantBuilder out;
            g_variant_builder_init(&out, G_VARIANT_TYPE("a(ia{sv})"));
            const gsize count = g_variant_n_children(ids);
            if (count == 0)
                for (int id : {0, kOpen, kSeparator, kQuit}) g_variant_builder_add(&out, "(i@a{sv})", id, self->properties(id));
            for (gsize i = 0; i < count; ++i) {
                gint32 id = 0;
                g_variant_get_child(ids, i, "i", &id);
                g_variant_builder_add(&out, "(i@a{sv})", id, self->properties(id));
            }
            g_variant_unref(ids);
            g_dbus_method_invocation_return_value(reply, g_variant_new("(@a(ia{sv}))", g_variant_builder_end(&out)));
        } else if (m == "GetProperty") {
            gint32 id = 0;
            const gchar* key = nullptr;
            g_variant_get(in, "(i&s)", &id, &key);
            GVariant* all = g_variant_ref_sink(self->properties(id));
            GVariant* value = g_variant_lookup_value(all, key, nullptr);
            if (value) {
                g_dbus_method_invocation_return_value(reply, g_variant_new("(v)", value));
                g_variant_unref(value);
            } else {
                g_dbus_method_invocation_return_error(reply, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "no such property");
            }
            g_variant_unref(all);
        } else if (m == "Event") {
            gint32 id = 0;
            const gchar* what = nullptr;
            g_variant_get_child(in, 0, "i", &id);
            g_variant_get_child(in, 1, "&s", &what);
            const bool click = std::string(what) == "clicked";
            g_dbus_method_invocation_return_value(reply, nullptr);
            if (click) self->clicked(id);
        } else if (m == "EventGroup") {
            GVariant* events = g_variant_get_child_value(in, 0);
            std::vector<int> clicks;
            for (gsize i = 0; i < g_variant_n_children(events); ++i) {
                GVariant* e = g_variant_get_child_value(events, i);
                gint32 id = 0;
                const gchar* what = nullptr;
                g_variant_get_child(e, 0, "i", &id);
                g_variant_get_child(e, 1, "&s", &what);
                if (std::string(what) == "clicked") clicks.push_back(id);
                g_variant_unref(e);
            }
            g_variant_unref(events);
            g_dbus_method_invocation_return_value(reply, g_variant_new("(@ai)", g_variant_new_array(G_VARIANT_TYPE_INT32, nullptr, 0)));
            for (int id : clicks) self->clicked(id);
        } else if (m == "AboutToShow") {
            g_dbus_method_invocation_return_value(reply, g_variant_new("(b)", FALSE));
        } else {  // AboutToShowGroup
            g_dbus_method_invocation_return_value(reply, g_variant_new("(@ai@ai)", g_variant_new_array(G_VARIANT_TYPE_INT32, nullptr, 0),
                                                                       g_variant_new_array(G_VARIANT_TYPE_INT32, nullptr, 0)));
        }
    }

    static GVariant* get(GDBusConnection*, const gchar*, const gchar*, const gchar* interface, const gchar* property, GError**,
                         gpointer data) {
        auto* self = static_cast<Impl*>(data);
        const std::string p = property;
        if (std::string(interface) == "com.canonical.dbusmenu") {
            if (p == "Version") return g_variant_new_uint32(3);
            if (p == "TextDirection") return g_variant_new_string("ltr");
            if (p == "Status") return g_variant_new_string("normal");
            return g_variant_new_strv(nullptr, 0);
        }
        if (p == "Category") return g_variant_new_string("ApplicationStatus");
        if (p == "Id") return g_variant_new_string("felidesk");
        if (p == "Title") return g_variant_new_string(self->options.title.c_str());
        if (p == "Status") return g_variant_new_string("Active");
        if (p == "WindowId") return g_variant_new_int32(0);
        if (p == "IconName") return g_variant_new_string(self->pictures.empty() ? "felidesk" : "");
        if (p == "IconPixmap") return self->pixmaps();
        if (p == "ToolTip")
            return g_variant_new("(s@a(iiay)ss)", "", g_variant_new_array(G_VARIANT_TYPE("(iiay)"), nullptr, 0),
                                 self->options.title.c_str(), "");
        if (p == "ItemIsMenu") return g_variant_new_boolean(FALSE);
        return g_variant_new_object_path(kMenuPath);
    }

    // a panel that shows such icons has appeared on the bus: the icon is offered to it
    static void watcherAppeared(GDBusConnection* bus, const gchar*, const gchar*, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        g_dbus_connection_call(
            bus, kWatcher, "/StatusNotifierWatcher", kWatcher, "RegisterStatusNotifierItem", g_variant_new("(s)", self->name.c_str()),
            nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
            [](GObject* source, GAsyncResult* result, gpointer d) {
                GError* error = nullptr;
                GVariant* out = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
                if (out) {
                    static_cast<Impl*>(d)->shown = true;
                    g_variant_unref(out);
                } else {
                    FD_WARN("tray icon not accepted: {}", error ? error->message : "unknown");
                    g_clear_error(&error);
                }
            },
            self);
    }

    static void watcherVanished(GDBusConnection*, const gchar*, gpointer data) { static_cast<Impl*>(data)->shown = false; }

    bool start() {
        // without a session bus GLib would try to start one: the desktop gives it, or there is no tray
        if (!std::getenv("DBUS_SESSION_BUS_ADDRESS")) {
            const char* runtime = std::getenv("XDG_RUNTIME_DIR");
            std::error_code ec;
            if (!runtime || !fs::exists(fs::path(runtime) / "bus", ec)) return false;
        }
        context = g_main_context_new();
        g_main_context_push_thread_default(context);
        GError* error = nullptr;
        bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
        if (!bus) {
            FD_INFO("no tray icon: {}", error ? error->message : "no session bus");
            g_clear_error(&error);
            g_main_context_pop_thread_default(context);
            return false;
        }
        g_dbus_connection_set_exit_on_close(bus, FALSE);
        info = g_dbus_node_info_new_for_xml(kXml, nullptr);
        static const GDBusInterfaceVTable table = {&Impl::call, &Impl::get, nullptr, {}};
        objects[0] = g_dbus_connection_register_object(bus, kItemPath, info->interfaces[0], &table, this, nullptr, nullptr);
        objects[1] = g_dbus_connection_register_object(bus, kMenuPath, info->interfaces[1], &table, this, nullptr, nullptr);
        name = "org.kde.StatusNotifierItem-" + std::to_string(::getpid()) + "-1";
        owned = g_bus_own_name_on_connection(bus, name.c_str(), G_BUS_NAME_OWNER_FLAGS_NONE, nullptr, nullptr, nullptr, nullptr);
        watched = g_bus_watch_name_on_connection(bus, kWatcher, G_BUS_NAME_WATCHER_FLAGS_NONE, &Impl::watcherAppeared,
                                                 &Impl::watcherVanished, this, nullptr);
        loop = g_main_loop_new(context, FALSE);
        g_main_context_pop_thread_default(context);
        thread = std::thread([this] {
            g_main_context_push_thread_default(context);
            g_main_loop_run(loop);
            g_main_context_pop_thread_default(context);
        });
        return true;
    }

    ~Impl() {
        if (thread.joinable()) {
            // asked from inside the loop, so that it cannot be asked before the loop runs
            GSource* source = g_idle_source_new();
            g_source_set_callback(
                source,
                [](gpointer l) -> gboolean {
                    g_main_loop_quit(static_cast<GMainLoop*>(l));
                    return G_SOURCE_REMOVE;
                },
                loop, nullptr);
            g_source_attach(source, context);
            g_source_unref(source);
            thread.join();
        }
        if (bus) {
            if (watched) g_bus_unwatch_name(watched);
            if (owned) g_bus_unown_name(owned);
            for (guint id : objects)
                if (id) g_dbus_connection_unregister_object(bus, id);
            g_object_unref(bus);
        }
        if (info) g_dbus_node_info_unref(info);
        if (loop) g_main_loop_unref(loop);
        if (context) g_main_context_unref(context);
    }
};

std::unique_ptr<Tray> Tray::create(TrayOptions options) {
    auto impl = std::make_unique<Impl>();
    impl->options = std::move(options);
    if (!impl->options.icon.empty())
        for (int size : {22, 32, 48, 64}) {
            auto bytes = pixmap(impl->options.icon, size);
            if (!bytes.empty()) impl->pictures.emplace_back(size, std::move(bytes));
        }
    if (!impl->start()) return nullptr;
    auto tray = std::unique_ptr<Tray>(new Tray());
    tray->impl_ = std::move(impl);
    return tray;
}

Tray::~Tray() = default;
bool Tray::shown() const { return impl_->shown; }

}  // namespace fd::ui

#else  // built without the session bus library

namespace fd::ui {
struct Tray::Impl {};
std::unique_ptr<Tray> Tray::create(TrayOptions) { return nullptr; }
Tray::~Tray() = default;
bool Tray::shown() const { return false; }
}  // namespace fd::ui

#endif
