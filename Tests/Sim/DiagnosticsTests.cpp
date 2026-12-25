#include "Check.hpp"

#include "Flux/Core/Diagnostics.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

using namespace Flux;

namespace {
    std::filesystem::path TestDirectory() {
        return std::filesystem::temp_directory_path() / "flux-plantages";
    }

    int Overflow(volatile int* depth) {
        volatile char room[4096];
        room[0] = static_cast<char>(*depth);
        *depth = *depth + 1;
        return *depth > 0 ? Overflow(depth) + room[0] : 0;
    }

    // Lance ce programme avec --planter ; vrai s'il a bien planté (code de sortie non nul).
    bool RunCrash(const std::string& kind) {
#ifdef _WIN32
        // cmd retire la première et la dernière apostrophe double de la ligne.
        const std::string command = "\"\"" + Platform::ToUtf8(Platform::GetExecutableDirectory() / "FluxSimTests.exe") + "\" --planter " + kind
            + " \"" + Platform::ToUtf8(TestDirectory()) + "\" >NUL 2>&1\"";
#else
        const std::string command = "\"" + (Platform::GetExecutableDirectory() / "FluxSimTests").string() + "\" --planter " + kind + " \""
            + TestDirectory().string() + "\" >/dev/null 2>&1";
#endif
        return std::system(command.c_str()) != 0;
    }

    std::string ReadText(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }

    // Un vrai plantage dans une copie du programme : le rapport dit ce qui s'est passé et finit par le journal.
    bool Reported(const std::string& kind, std::string_view error, std::string_view message) {
        std::error_code ignored;
        std::filesystem::remove_all(TestDirectory(), ignored);
        CHECK(RunCrash(kind));
        std::string report;
        bool dump = false;
        for (const auto& entry : std::filesystem::directory_iterator(TestDirectory())) {
            const std::string name = Platform::ToUtf8(entry.path().filename());
            if (name.starts_with("Essai-plantage-") && name.ends_with(".txt")) {
                report = ReadText(entry.path());
            }
            dump = dump || (name.ends_with(".dmp") && entry.file_size() > 0);
        }
        const bool complete = report.contains("Essai 1.0 a planté") && report.contains(error) && report.contains(message)
            && report.contains("Pile des appels") && report.contains("dernier message avant") && report.contains("FluxSimTests");
        if (!complete) {
            std::printf("rapport « %s » :\n%s\n", kind.c_str(), report.c_str());
        }
        CHECK(complete);
#ifdef _WIN32
        CHECK(dump);
#else
        CHECK(!dump);
#endif
        CHECK(ReadText(TestDirectory() / "Essai.log").contains("Attention : dernier message avant"));
        std::filesystem::remove_all(TestDirectory(), ignored);
        return true;
    }
}

int CrashOnPurpose(const char* kind, const char* directory) {
#if defined(_MSC_VER) && defined(_DEBUG)
    _set_abort_behavior(0, _WRITE_ABORT_MSG); // sinon une fenêtre attend une réponse avant le rapport
#endif
    StartDiagnostics({.program = "Essai", .version = "1.0", .showMessage = false, .directory = Platform::PathFromUtf8(directory)});
    Log::Warning("dernier message avant le plantage");
    const std::string_view name = kind;
    if (name == "acces") {
        volatile int* nowhere = nullptr;
        *nowhere = 1;
    } else if (name == "exception") {
        throw std::runtime_error("message de l'exception");
    } else if (name == "fil") {
        std::jthread([] { throw std::runtime_error("message du fil"); }).join();
    } else if (name == "pile") {
        volatile int depth = 0;
        return Overflow(&depth);
    }
    return 0;
}

bool RunDiagnosticsTests() {
#if defined(_WIN32) && !defined(_MSC_VER)
    constexpr std::string_view Uncaught = "Erreur : "; // MinGW : ses exceptions ont un autre code
#else
    constexpr std::string_view Uncaught = "exception C++ jamais attrapée";
#endif
    CHECK(Reported("acces", "accès à une adresse interdite", ""));
    CHECK(Reported("exception", Uncaught, "message de l'exception"));
    CHECK(Reported("fil", Uncaught, "message du fil"));
#ifdef _WIN32
    CHECK(Reported("pile", "pile débordée", ""));
#else
    CHECK(Reported("pile", "accès à une adresse interdite", ""));
#endif
    return true;
}
