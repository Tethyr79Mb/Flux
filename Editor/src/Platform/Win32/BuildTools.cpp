#include "Platform/BuildTools.hpp"

#include <Flux/Platform/Filesystem.hpp>

#include <windows.h>
#include <shellapi.h>

#include <format>
#include <optional>

namespace FluxEditor::BuildTools {
    namespace {
        struct ProcessResult
        {
            bool started = false;
            DWORD exitCode = 1;
            std::string output;
        };

        // Lance commandLine sans fenêtre, attend sa fin et rend sa sortie (stdout et stderr mêlés, UTF-8 ou page de code
        // de la console : gardée telle quelle).
        ProcessResult Run(const std::wstring& commandLine) {
            ProcessResult result;
            SECURITY_ATTRIBUTES security{.nLength = sizeof(SECURITY_ATTRIBUTES), .bInheritHandle = TRUE};
            HANDLE readPipe = nullptr;
            HANDLE writePipe = nullptr;
            if (!CreatePipe(&readPipe, &writePipe, &security, 0)) {
                return result;
            }
            SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0); // seule l'extrémité d'écriture passe à l'enfant
            STARTUPINFOW startup{.cb = sizeof(STARTUPINFOW)};
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdOutput = writePipe;
            startup.hStdError = writePipe;
            startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
            PROCESS_INFORMATION process{};
            std::wstring mutableLine = commandLine; // CreateProcessW peut écrire dans la ligne de commande
            result.started = CreateProcessW(nullptr, mutableLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                            nullptr, &startup, &process) != 0;
            CloseHandle(writePipe); // sinon la lecture n'atteint jamais la fin
            if (result.started) {
                char buffer[4096];
                DWORD read = 0;
                while (ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
                    result.output.append(buffer, read);
                }
                WaitForSingleObject(process.hProcess, INFINITE);
                GetExitCodeProcess(process.hProcess, &result.exitCode);
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
            }
            CloseHandle(readPipe);
            return result;
        }

        // Les messages de MSVC arrivent dans la page de code de la console (OEM : 850 en français), pas en UTF-8 :
        // convertis pour le journal, sauf s'ils sont déjà en UTF-8 valide.
        std::string ToUtf8(const std::string& text) {
            if (text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                                                    nullptr, 0) > 0) {
                return text;
            }
            const int wideLength = MultiByteToWideChar(CP_OEMCP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
            MultiByteToWideChar(CP_OEMCP, 0, text.data(), static_cast<int>(text.size()), wide.data(), wideLength);
            const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLength, nullptr, 0, nullptr, nullptr);
            std::string utf8(static_cast<std::size_t>(length), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLength, utf8.data(), length, nullptr, nullptr);
            return utf8;
        }

        std::wstring Quote(const std::filesystem::path& path) {
            return L"\"" + path.wstring() + L"\"";
        }

        // Dossier d'installation de Visual Studio le plus récent (avec les outils C++), par vswhere.
        std::optional<std::filesystem::path> FindVisualStudio() {
            wchar_t programFiles[MAX_PATH];
            const DWORD length = GetEnvironmentVariableW(L"ProgramFiles(x86)", programFiles, MAX_PATH);
            if (length == 0 || length >= MAX_PATH) {
                return std::nullopt;
            }
            const std::filesystem::path vswhere =
                std::filesystem::path(programFiles) / L"Microsoft Visual Studio" / L"Installer" / L"vswhere.exe";
            if (!std::filesystem::exists(vswhere)) {
                return std::nullopt;
            }
            ProcessResult found = Run(Quote(vswhere) + L" -latest -products * -requires "
                                                       L"Microsoft.VisualStudio.Component.VC.Tools.x86.x64 "
                                                       L"-property installationPath -utf8");
            while (!found.output.empty() && (found.output.back() == '\n' || found.output.back() == '\r')) {
                found.output.pop_back();
            }
            if (!found.started || found.exitCode != 0 || found.output.empty()) {
                return std::nullopt;
            }
            return Flux::Platform::PathFromUtf8(found.output);
        }
    }

    BuildResult BuildTarget(std::string_view target) {
        const std::optional<std::filesystem::path> studio = FindVisualStudio();
        if (!studio) {
            return {.ok = false, .output = "Visual Studio (avec les outils C++) introuvable : vswhere ne répond pas."};
        }
        const std::filesystem::path vcvars = *studio / L"VC" / L"Auxiliary" / L"Build" / L"vcvars64.bat";
        // cmd /s /c "..." : les guillemets extérieurs sont retirés, ceux des chemins restent.
        const std::wstring command = L"cmd.exe /d /s /c \"" + Quote(vcvars) + L" >nul && "
                                   + Quote(Flux::Platform::PathFromUtf8(FLUX_CMAKE_COMMAND)) + L" --build "
                                   + Quote(Flux::Platform::PathFromUtf8(FLUX_BUILD_DIRECTORY)) + L" --target "
                                   + Flux::Platform::PathFromUtf8(std::string(target)).wstring() + L"\"";
        const ProcessResult run = Run(command);
        if (!run.started) {
            return {.ok = false, .output = "lancement de la compilation impossible (cmd.exe)"};
        }
        return {.ok = run.exitCode == 0, .output = ToUtf8(run.output)};
    }

    bool OpenInVisualStudio(const std::filesystem::path& file, int line) {
        if (const std::optional<std::filesystem::path> studio = FindVisualStudio()) {
            const std::filesystem::path devenv = *studio / L"Common7" / L"IDE" / L"devenv.exe";
            // /Edit : dans l'instance déjà ouverte ; /Command : aller à la ligne.
            std::wstring command = Quote(devenv) + L" /Edit " + Quote(file);
            if (line > 1) {
                command += std::format(L" /Command \"Edit.GoTo {}\"", line);
            }
            STARTUPINFOW startup{.cb = sizeof(STARTUPINFOW)};
            PROCESS_INFORMATION process{};
            if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
                return true;
            }
        }
        return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", file.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
    }

    std::filesystem::path GetSourceDirectory() {
        return Flux::Platform::PathFromUtf8(FLUX_SOURCE_DIRECTORY);
    }
}
