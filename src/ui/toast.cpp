#include "ui/toast.h"

#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Notifications.h>

#include <deque>

#include "core/log.h"
#include "ui/app_icon.h"

namespace fd::ui {

namespace wun = winrt::Windows::UI::Notifications;
namespace xml = winrt::Windows::Data::Xml::Dom;

namespace {
// Click handlers live as long as the objects they are attached to.
std::deque<wun::ToastNotification>& recentToasts() {
    static auto* toasts = new std::deque<wun::ToastNotification>();  // never destroyed after COM
    return *toasts;
}
}  // namespace

bool showToast(const std::wstring& title, const std::wstring& text, const fs::path& picture,
               std::function<void()> activated) {
    try {
        xml::XmlDocument document;
        document.LoadXml(
            L"<toast><visual><binding template='ToastGeneric'><text/><text/>"
            L"<image placement='appLogoOverride'/></binding></visual></toast>");
        // values are set through the DOM: names sent by the other computer cannot inject markup
        const auto texts = document.GetElementsByTagName(L"text");
        texts.Item(0).InnerText(title);
        texts.Item(1).InnerText(text);
        std::wstring uri = L"file:///" + picture.native();
        for (wchar_t& c : uri)
            if (c == L'\\') c = L'/';
        document.GetElementsByTagName(L"image").Item(0).as<xml::XmlElement>().SetAttribute(L"src", uri);

        wun::ToastNotification toast(document);
        toast.Activated([activated = std::move(activated)](auto&&, auto&&) { activated(); });
        const auto notifier = wun::ToastNotificationManager::CreateToastNotifier(kAppUserModelId);
        notifier.Show(toast);
        recentToasts().push_back(toast);
        if (recentToasts().size() > 8) recentToasts().pop_front();
        return true;
    } catch (const winrt::hresult_error& e) {
        FD_WARN("toast notification unavailable: {}", hrText(e.code()));
        return false;
    }
}

void clearToasts() {
    if (recentToasts().empty()) return;
    try {
        recentToasts().clear();
        wun::ToastNotificationManager::History().Clear(kAppUserModelId);
    } catch (const winrt::hresult_error& e) {
        FD_WARN("cannot clear notifications: {}", hrText(e.code()));
    }
}

}  // namespace fd::ui
