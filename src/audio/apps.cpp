// Process loopback is declared only from this Windows version on; older systems are detected
// while running (appCaptureSupported).
#define NTDDI_VERSION 0x0A00000A
#include "audio/apps.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <tlhelp32.h>
#include <wrl/implements.h>

#include <algorithm>
#include <mutex>
#include <set>

#include "core/log.h"

namespace fd::audio {
namespace {

constexpr size_t kPrimeSamples = 48000 / 50 * 2;  // 20 ms before a source starts to be heard
constexpr size_t kMaxSamples = 48000 / 100 * 8 * 2;  // never more than 80 ms behind

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// The name shown for a program: its description, else the file name without extension.
std::string programName(uint32_t pid, const std::string& exe) {
    std::string name;
    if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path[1024];
        DWORD length = 1024;
        if (QueryFullProcessImageNameW(process, 0, path, &length)) {
            DWORD unused = 0;
            if (const DWORD size = GetFileVersionInfoSizeW(path, &unused)) {
                std::vector<uint8_t> data(size);
                struct Translation {
                    WORD language, codepage;
                }* translations = nullptr;
                UINT bytes = 0;
                if (GetFileVersionInfoW(path, 0, size, data.data()) &&
                    VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translations),
                                   &bytes) &&
                    bytes >= sizeof(Translation)) {
                    wchar_t query[80];
                    swprintf_s(query, L"\\StringFileInfo\\%04x%04x\\FileDescription", translations[0].language,
                               translations[0].codepage);
                    wchar_t* text = nullptr;
                    UINT chars = 0;
                    if (VerQueryValueW(data.data(), query, reinterpret_cast<void**>(&text), &chars) && chars > 1)
                        name = narrow(std::wstring_view(text, wcsnlen(text, chars)));
                }
            }
        }
        CloseHandle(process);
    }
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.empty()) {
        name = exe.size() > 4 && exe.ends_with(".exe") ? exe.substr(0, exe.size() - 4) : exe;
        if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    }
    return name.substr(0, 60);
}

std::map<uint32_t, ProcessEntry> snapshotProcesses() {
    std::map<uint32_t, ProcessEntry> out;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W e{sizeof e};
    for (BOOL more = Process32FirstW(snapshot, &e); more; more = Process32NextW(snapshot, &e)) {
        ProcessEntry p{e.th32ProcessID, e.th32ParentProcessID, lower(narrow(e.szExeFile)), 0};
        if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid)) {
            FILETIME created{}, exited{}, kernel{}, user{};
            if (GetProcessTimes(process, &created, &exited, &kernel, &user))
                p.started = (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
            CloseHandle(process);
        }
        out[p.pid] = std::move(p);
    }
    CloseHandle(snapshot);
    return out;
}

// The parent process, unless it is gone (its number may belong to a newer program by now).
const ProcessEntry* parentOf(const std::map<uint32_t, ProcessEntry>& all, const ProcessEntry& p) {
    auto it = all.find(p.parent);
    if (it == all.end() || it->second.pid == p.pid) return nullptr;
    if (p.started && it->second.started && it->second.started > p.started) return nullptr;
    return &it->second;
}

std::vector<SessionEntry> sessions() {
    std::vector<SessionEntry> out;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDeviceCollection> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)))
        return out;
    UINT count = 0;
    devices->GetCount(&count);
    for (UINT d = 0; d < count; ++d) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> list;
        if (FAILED(devices->Item(d, &device)) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(manager.GetAddressOf()))) ||
            FAILED(manager->GetSessionEnumerator(&list)))
            continue;
        int n = 0;
        list->GetCount(&n);
        for (int i = 0; i < n; ++i) {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> detail;
            if (FAILED(list->GetSession(i, &control)) || FAILED(control.As(&detail))) continue;
            if (detail->IsSystemSoundsSession() == S_OK) continue;
            DWORD pid = 0;
            AudioSessionState state = AudioSessionStateExpired;
            if (FAILED(detail->GetProcessId(&pid)) || !pid || FAILED(control->GetState(&state)) ||
                state == AudioSessionStateExpired)
                continue;
            out.push_back({pid, state == AudioSessionStateActive});
        }
    }
    return out;
}

class Activation : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                                       Microsoft::WRL::FtmBase,
                                                       IActivateAudioInterfaceCompletionHandler> {
public:
    Activation() : done(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~Activation() { CloseHandle(done); }
    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation*) override {
        SetEvent(done);
        return S_OK;
    }
    HANDLE done;
};

}  // namespace

std::vector<AppInfo> groupApps(const std::vector<SessionEntry>& sessions,
                               const std::map<uint32_t, ProcessEntry>& processes, uint32_t self) {
    struct Root {
        bool active = false;
    };
    std::map<uint32_t, Root> roots;
    for (const auto& s : sessions) {
        auto it = processes.find(s.pid);
        if (it == processes.end()) continue;
        const ProcessEntry* top = &it->second;
        // browsers and chat programs play from a helper: go up while the program is the same
        std::set<uint32_t> seen{top->pid};
        while (const ProcessEntry* parent = parentOf(processes, *top)) {
            if (parent->exe != top->exe || !seen.insert(parent->pid).second) break;
            top = parent;
        }
        // explorer.exe starts nearly everything: capturing its tree would capture all of it
        if (top->pid == self || top->exe == "explorer.exe") continue;
        roots[top->pid].active |= s.active;
    }
    // a root started (directly or not) by another root belongs to that one
    std::map<uint32_t, uint32_t> owner;
    for (const auto& [pid, _] : roots) {
        uint32_t best = pid;
        const ProcessEntry* p = &processes.at(pid);
        std::set<uint32_t> seen{pid};
        while ((p = parentOf(processes, *p)) && seen.insert(p->pid).second)
            if (roots.count(p->pid)) best = p->pid;
        owner[pid] = best;
    }
    std::map<std::string, AppInfo> apps;
    std::map<std::string, std::vector<std::string>> inside;
    for (const auto& [pid, root] : roots) {
        const ProcessEntry& top = processes.at(owner[pid]);
        AppInfo& app = apps[top.exe];
        app.id = top.exe;
        app.active |= root.active;
        if (owner[pid] == pid)
            app.processes.push_back(pid);
        else if (const std::string& child = processes.at(pid).exe; child != top.exe)
            inside[top.exe].push_back(child);
    }
    std::vector<AppInfo> out;
    for (auto& [id, app] : apps) {
        // names are filled in by the caller; here the programs that share the entry are listed
        app.name = id;
        auto& more = inside[id];
        std::sort(more.begin(), more.end());
        more.erase(std::unique(more.begin(), more.end()), more.end());
        for (const auto& child : more) app.name += " + " + child;
        out.push_back(std::move(app));
    }
    return out;
}

std::vector<AppInfo> listApps(bool names) {
    const auto processes = snapshotProcesses();
    auto apps = groupApps(sessions(), processes, GetCurrentProcessId());
    if (!names) return apps;
    // a program's description is read from its file once
    static std::mutex mutex;
    static std::map<std::string, std::string> known;
    std::lock_guard lock(mutex);
    for (auto& app : apps) {
        std::string shown;
        size_t from = 0;
        while (from <= app.name.size()) {
            const size_t plus = app.name.find(" + ", from);
            const std::string exe = app.name.substr(from, plus == std::string::npos ? plus : plus - from);
            uint32_t pid = exe == app.id && !app.processes.empty() ? app.processes.front() : 0;
            if (!pid)
                for (const auto& [number, p] : processes)
                    if (p.exe == exe) {
                        pid = number;
                        break;
                    }
            auto it = known.find(exe);
            if (it == known.end()) it = known.emplace(exe, programName(pid, exe)).first;
            shown += (shown.empty() ? "" : " + ") + it->second;
            if (plus == std::string::npos) break;
            from = plus + 3;
        }
        app.name = shown.substr(0, 80);
    }
    std::sort(apps.begin(), apps.end(), [](const AppInfo& a, const AppInfo& b) { return lower(a.name) < lower(b.name); });
    return apps;
}

struct AppCapture::Impl {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
};

AppCapture::AppCapture(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AppCapture::~AppCapture() {
    if (impl_->client) impl_->client->Stop();
}

std::unique_ptr<AppCapture> AppCapture::open(uint32_t pid) {
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT variant{};
    variant.vt = VT_BLOB;
    variant.blob.cbSize = sizeof params;
    variant.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    auto handler = Microsoft::WRL::Make<Activation>();
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    if (!handler || FAILED(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient),
                                                       &variant, handler.Get(), &operation)))
        return nullptr;
    if (WaitForSingleObject(handler->done, 2000) != WAIT_OBJECT_0) return nullptr;
    HRESULT result = E_FAIL;
    ComPtr<IUnknown> activated;
    auto impl = std::make_unique<Impl>();
    if (FAILED(operation->GetActivateResult(&result, &activated)) || FAILED(result) || FAILED(activated.As(&impl->client)))
        return nullptr;
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = 2;
    format.nSamplesPerSec = 48000;
    format.wBitsPerSample = 32;
    format.nBlockAlign = 8;
    format.nAvgBytesPerSec = 48000 * 8;
    if (FAILED(impl->client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, 2'000'000, 0,
                                        &format, nullptr)) ||
        FAILED(impl->client->GetService(IID_PPV_ARGS(&impl->capture))) || FAILED(impl->client->Start()))
        return nullptr;
    return std::unique_ptr<AppCapture>(new AppCapture(std::move(impl)));
}

bool AppCapture::read(std::deque<float>& out) {
    UINT32 next = 0;
    if (FAILED(impl_->capture->GetNextPacketSize(&next))) return false;
    while (next) {
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        if (FAILED(impl_->capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) return false;
        const size_t samples = static_cast<size_t>(frames) * 2;
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
            out.insert(out.end(), samples, 0.0f);
        else
            out.insert(out.end(), reinterpret_cast<float*>(data), reinterpret_cast<float*>(data) + samples);
        if (FAILED(impl_->capture->ReleaseBuffer(frames)) || FAILED(impl_->capture->GetNextPacketSize(&next)))
            return false;
    }
    return true;
}

bool appCaptureSupported() {
    static const bool supported = [] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool ok = AppCapture::open(GetCurrentProcessId()) != nullptr;
        if (SUCCEEDED(com)) CoUninitialize();
        if (!ok) FD_INFO("this Windows cannot capture single applications: no audio mixer");
        return ok;
    }();
    return supported;
}

void mixInto(MixSource& source, float gain, float* out, size_t frames) {
    auto& s = source.samples;
    if (s.size() > kMaxSamples) s.erase(s.begin(), s.begin() + (s.size() - kPrimeSamples));
    if (!source.started && s.size() < std::max(kPrimeSamples, frames * 2)) return;
    source.started = true;
    const size_t n = std::min(s.size(), frames * 2);
    for (size_t i = 0; i < n; ++i) out[i] += s[i] * gain;
    s.erase(s.begin(), s.begin() + n);
    if (n < frames * 2) source.started = false;  // ran dry: build the cushion again
}

}  // namespace fd::audio
