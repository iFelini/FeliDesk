// Publisher's tool for update releases. The private key stays on this computer, sealed with
// the Windows account (DPAPI); only the public part is built into FeliDesk.
//
//   felidesk_sign key  <keyfile>                          creates the key if missing and
//                                                         prints the public part
//   felidesk_sign sign <keyfile> <setup.exe> <version>    writes <setup.exe>.sig
#include <windows.h>

#include <cstdio>

#include "crypto/crypto.h"
#include "update/updater.h"

using namespace fd;

int wmain(int argc, wchar_t** argv) {
    try {
        const std::wstring command = argc > 1 ? argv[1] : L"";
        if (command == L"key" && argc == 3) {
            const fs::path file = argv[2];
            std::error_code ec;
            if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
            const auto key = crypto::Identity::loadOrCreate(file);
            std::printf("%s\n", base64Encode(key->publicKey()).c_str());
            return 0;
        }
        if ((command == L"sign" || command == L"sign-appimage") && argc == 5) {
            const bool appImage = command == L"sign-appimage";
            auto message = [appImage](const std::string& v, const std::string& h) {
                return appImage ? update::signedAppImageMessage(v, h) : update::signedMessage(v, h);
            };
            std::error_code ec;
            // never create a key here: a release signed with a new one would be refused
            if (!fs::exists(argv[2], ec)) {
                std::fprintf(stderr, "signing key not found\n");
                return 1;
            }
            const auto key = crypto::Identity::loadOrCreate(argv[2]);
            const fs::path setup = argv[3];
            const std::string version = narrow(argv[4]);
            HANDLE h = CreateFileW(setup.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                std::fprintf(stderr, "cannot read the setup\n");
                return 1;
            }
            const std::string hash = update::hashFile(h);
            CloseHandle(h);
            if (hash.empty() || !update::compareVersions(version, version)) {
                std::fprintf(stderr, "invalid setup or version\n");
                return 1;
            }
            const Bytes signature = key->sign(message(version, hash));
            if (!crypto::verifySignature(key->publicKey(), message(version, hash), signature)) {
                std::fprintf(stderr, "signature check failed\n");
                return 1;
            }
            const std::string text = base64Encode(signature) + "\n";
            fs::path out = setup;
            out += L".sig";
            if (!writeFileAtomic(out, text.data(), text.size())) {
                std::fprintf(stderr, "cannot write the signature\n");
                return 1;
            }
            std::printf("signed %s\n", pathUtf8(out.filename()).c_str());
            return 0;
        }
        std::fprintf(stderr, "usage: felidesk_sign key <keyfile> | sign <keyfile> <setup> <version>\n");
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
