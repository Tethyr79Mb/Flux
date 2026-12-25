#include "Platform/CrashHandler.hpp"

#include "Platform/Win32/Win32Utf.hpp"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>

#include <windows.h>
#include <dbghelp.h>

namespace Flux::Platform {
    namespace {
        // Codes à nous (bit 29 : pas un code de Windows), pour ce qui n'arrive pas par une exception.
        constexpr DWORD AbortCode = 0xE0F10001;
        constexpr DWORD InvalidParameterCode = 0xE0F10002;
        constexpr DWORD CppExceptionCode = 0xE06D7363; // « throw » de MSVC
        // Le rapport ne doit pas retenir un programme mort : au-delà, il finit sans la suite.
        constexpr DWORD ReportTimeout = 30000;
        constexpr std::size_t MaxPath = 1024;

        // Tout est prêt d'avance, dans des tampons fixes : pendant un plantage, le tas est peut-être abîmé, ou son
        // verrou tenu par le fil arrêté.
        struct State
        {
            wchar_t reportPrefix[MaxPath]{};
            wchar_t logFile[MaxPath]{};
            wchar_t symbolPath[MaxPath]{};
            char title[256]{};
            bool showMessage = false;

            HANDLE requested = nullptr;
            HANDLE written = nullptr;
            DWORD reporterThread = 0;
            std::atomic<bool> crashed = false;

            // Le plantage en cours, rempli par le fil qui plante.
            HANDLE thread = nullptr;
            DWORD threadId = 0;
            EXCEPTION_POINTERS* exception = nullptr;
            char message[512]{};

            wchar_t reportFile[MaxPath]{};
            char line[2048]{};
        };
        State g_state;

        void Append(HANDLE file, const char* text) {
            DWORD count = 0;
            WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &count, nullptr);
        }

        template <class... Args>
        void AppendFormat(HANDLE file, const char* format, Args... args) {
            std::snprintf(g_state.line, sizeof(g_state.line), format, args...);
            Append(file, g_state.line);
        }

        const char* Describe(DWORD code) {
            switch (code) {
                case EXCEPTION_ACCESS_VIOLATION: return "accès à une adresse interdite";
                case EXCEPTION_STACK_OVERFLOW: return "pile débordée (récursion sans fin ?)";
                case EXCEPTION_ILLEGAL_INSTRUCTION: return "instruction inconnue du processeur";
                case EXCEPTION_INT_DIVIDE_BY_ZERO: return "division entière par zéro";
                case EXCEPTION_IN_PAGE_ERROR: return "lecture d'une page du disque impossible";
                case EXCEPTION_BREAKPOINT: return "point d'arrêt (assertion ?)";
                case CppExceptionCode: return "exception C++ jamais attrapée";
                case AbortCode: return "arrêt demandé par le programme (abort, assertion ou exception C++ jamais attrapée)";
                case InvalidParameterCode: return "argument invalide donné à la bibliothèque C";
                default: return "exception";
            }
        }

        // Texte de l'exception C++ (what), lu dans les tables que MSVC joint à chaque throw : l'exception n'est
        // attrapée par personne, std::current_exception ne la voit pas d'ici.
        const char* FindExceptionMessage(const EXCEPTION_RECORD& record) {
#if defined(_MSC_VER) && defined(_M_X64)
            struct ThrowInfo { std::uint32_t attributes; std::int32_t unwind, forward, types; };
            struct CatchableType { std::uint32_t properties; std::int32_t type, objectOffset, virtualBase, virtualOffset, size, copy; };
            struct TypeName { const void* table; void* spare; char name[1]; };
            if (record.ExceptionCode != CppExceptionCode || record.NumberParameters < 4 || record.ExceptionInformation[1] == 0
                || record.ExceptionInformation[2] == 0) {
                return nullptr;
            }
            const ULONG_PTR image = record.ExceptionInformation[3];
            const auto* info = reinterpret_cast<const ThrowInfo*>(record.ExceptionInformation[2]);
            const auto* types = reinterpret_cast<const std::int32_t*>(image + info->types); // leur nombre, puis eux
            for (std::int32_t i = 0; i < types[0]; ++i) {
                const auto* type = reinterpret_cast<const CatchableType*>(image + types[i + 1]);
                const auto* name = reinterpret_cast<const TypeName*>(image + type->type);
                if (type->virtualBase < 0 && std::strcmp(name->name, ".?AVexception@std@@") == 0) {
                    return reinterpret_cast<const std::exception*>(record.ExceptionInformation[1] + type->objectOffset)->what();
                }
            }
#else
            static_cast<void>(record);
#endif
            return nullptr;
        }

        // « FluxSim.dll+0x1234 », plus le nom et la ligne quand le .pdb est là.
        void AppendAddress(HANDLE file, DWORD64 address) {
            HMODULE module = nullptr;
            wchar_t path[MaxPath];
            char name[MaxPath] = "?";
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(address), &module)
                && GetModuleFileNameW(module, path, MaxPath) > 0) {
                const wchar_t* slash = std::wcsrchr(path, L'\\');
                WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : path, -1, name, sizeof(name), nullptr, nullptr);
            }
            AppendFormat(file, "%s+0x%llx", name, static_cast<unsigned long long>(address - reinterpret_cast<DWORD64>(module)));
        }

        void AppendSymbol(HANDLE file, DWORD64 address) {
            alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 1024]{};
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = 1024;
            DWORD64 offset = 0;
            if (SymFromAddr(GetCurrentProcess(), address, &offset, symbol)) {
                AppendFormat(file, "  %s+0x%llx", symbol->Name, static_cast<unsigned long long>(offset));
            }
            IMAGEHLP_LINE64 line{};
            line.SizeOfStruct = sizeof(line);
            DWORD column = 0;
            if (SymGetLineFromAddr64(GetCurrentProcess(), address, &column, &line)) {
                AppendFormat(file, "  (%s:%lu)", line.FileName, static_cast<unsigned long>(line.LineNumber));
            }
        }

        void AppendStack(HANDLE file) {
            Append(file, "\r\nPile des appels (le plus récent d'abord) :\r\n");
            const HANDLE process = GetCurrentProcess();
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS);
            SymInitializeW(process, g_state.symbolPath, TRUE);
            CONTEXT context = *g_state.exception->ContextRecord; // StackWalk64 la modifie
            STACKFRAME64 frame{};
            frame.AddrPC = {.Offset = context.Rip, .Segment = 0, .Mode = AddrModeFlat};
            frame.AddrFrame = {.Offset = context.Rbp, .Segment = 0, .Mode = AddrModeFlat};
            frame.AddrStack = {.Offset = context.Rsp, .Segment = 0, .Mode = AddrModeFlat};
            for (int i = 0; i < 64; ++i) {
                if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, g_state.thread, &frame, &context, nullptr,
                                 SymFunctionTableAccess64, SymGetModuleBase64, nullptr)
                    || frame.AddrPC.Offset == 0) {
                    break;
                }
                // Adresse de retour : celle de l'instruction après l'appel, peut-être déjà la ligne suivante.
                const DWORD64 address = i == 0 ? frame.AddrPC.Offset : frame.AddrPC.Offset - 1;
                Append(file, "  ");
                AppendAddress(file, address);
                AppendSymbol(file, address);
                Append(file, "\r\n");
            }
        }

        void AppendLogEnd(HANDLE file) {
            const HANDLE log = CreateFileW(g_state.logFile, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (log == INVALID_HANDLE_VALUE) {
                return;
            }
            Append(file, "\r\nFin du journal :\r\n");
            static char text[8192];
            LARGE_INTEGER size{};
            GetFileSizeEx(log, &size);
            LARGE_INTEGER start{};
            start.QuadPart = size.QuadPart > static_cast<LONGLONG>(sizeof(text)) ? size.QuadPart - static_cast<LONGLONG>(sizeof(text)) : 0;
            SetFilePointerEx(log, start, nullptr, FILE_BEGIN);
            DWORD count = 0;
            ReadFile(log, text, sizeof(text), &count, nullptr);
            CloseHandle(log);
            // À partir d'une ligne entière.
            DWORD first = 0;
            while (start.QuadPart > 0 && first < count && text[first++] != '\n') {
            }
            DWORD written = 0;
            WriteFile(file, text + first, count - first, &written, nullptr);
        }

        void WriteDump(const wchar_t* path) {
            const HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                return;
            }
            MINIDUMP_EXCEPTION_INFORMATION information{
                .ThreadId = g_state.threadId, .ExceptionPointers = g_state.exception, .ClientPointers = FALSE};
            // Piles de tous les fils et ce que leurs variables désignent : quelques Mo, pas toute la mémoire du jeu.
            const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo
                                                         | MiniDumpWithUnloadedModules);
            MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, &information, nullptr, nullptr);
            CloseHandle(file);
        }

        // Du plus sûr au plus fragile : si la suite échoue, le début est déjà sur le disque.
        void WriteReport() {
            SYSTEMTIME time{};
            GetLocalTime(&time);
            static wchar_t base[MaxPath];
            std::swprintf(base, MaxPath, L"%ls%04d-%02d-%02d-%02d%02d%02d", g_state.reportPrefix, time.wYear, time.wMonth, time.wDay,
                          time.wHour, time.wMinute, time.wSecond);
            std::swprintf(g_state.reportFile, MaxPath, L"%ls.txt", base);
            const HANDLE file = CreateFileW(g_state.reportFile, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                g_state.reportFile[0] = L'\0';
                return;
            }
            const EXCEPTION_RECORD& record = *g_state.exception->ExceptionRecord;
            AppendFormat(file, "%s a planté le %02d/%02d/%04d à %02d:%02d:%02d.\r\n", g_state.title, time.wDay, time.wMonth, time.wYear,
                         time.wHour, time.wMinute, time.wSecond);
            AppendFormat(file, "Erreur : %s (0x%08lx)", Describe(record.ExceptionCode), static_cast<unsigned long>(record.ExceptionCode));
            if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2) {
                const ULONG_PTR access = record.ExceptionInformation[0];
                AppendFormat(file, ", %s de 0x%llx", access == 0 ? "lecture" : access == 1 ? "écriture" : "exécution",
                             static_cast<unsigned long long>(record.ExceptionInformation[1]));
            }
            Append(file, "\r\nEndroit : ");
            AppendAddress(file, reinterpret_cast<DWORD64>(record.ExceptionAddress));
            Append(file, "\r\n");
            if (g_state.message[0] != '\0') {
                AppendFormat(file, "Message : %s\r\n", g_state.message);
            } else if (const char* message = FindExceptionMessage(record)) {
                AppendFormat(file, "Message : %s\r\n", message);
            }
            FlushFileBuffers(file);

            static wchar_t dump[MaxPath];
            std::swprintf(dump, MaxPath, L"%ls.dmp", base);
            WriteDump(dump);
            AppendStack(file);
            AppendLogEnd(file);
            CloseHandle(file);
        }

        // Écrit depuis un fil à part, créé d'avance : celui qui plante n'a peut-être plus de pile.
        DWORD WINAPI Reporter(void*) {
            WaitForSingleObject(g_state.requested, INFINITE);
            WriteReport();
            SetEvent(g_state.written);
            return 0;
        }

        [[noreturn]] void Crash(EXCEPTION_POINTERS* exception) {
            const DWORD code = exception->ExceptionRecord->ExceptionCode;
            if (GetCurrentThreadId() == g_state.reporterThread) {
                TerminateProcess(GetCurrentProcess(), code); // le rapport lui-même a planté : garder ce qui est écrit
            }
            if (g_state.crashed.exchange(true)) {
                Sleep(INFINITE); // un autre fil plante aussi : le premier est décrit, puis termine tout le monde
            }
            DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_state.thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
            g_state.threadId = GetCurrentThreadId();
            g_state.exception = exception;
            SetEvent(g_state.requested);
            const bool written = WaitForSingleObject(g_state.written, ReportTimeout) == WAIT_OBJECT_0;
            if (written && g_state.showMessage && g_state.reportFile[0] != L'\0') {
                static wchar_t text[MaxPath + 256];
                std::swprintf(text, MaxPath + 256, L"Le programme s'est arrêté à cause d'une erreur.\n\nLe rapport est dans :\n%ls",
                              g_state.reportFile);
                MessageBoxW(nullptr, text, L"Plantage", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
            }
            TerminateProcess(GetCurrentProcess(), code);
            Sleep(INFINITE);
            std::abort(); // jamais atteint
        }

        LONG WINAPI OnException(EXCEPTION_POINTERS* exception) {
            Crash(exception);
        }

        // Plantage sans exception de Windows : la pile est celle d'ici.
        [[noreturn]] void CrashHere(DWORD code) {
            CONTEXT context{};
            RtlCaptureContext(&context);
            EXCEPTION_RECORD record{};
            record.ExceptionCode = code;
            record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
            EXCEPTION_POINTERS pointers{&record, &context};
            Crash(&pointers);
        }

        // std::terminate finit aussi ici (exception sortie d'un std::jthread ou d'une fonction noexcept). Pas de
        // std::set_terminate : MSVC en garde un par fil.
        void OnAbort(int) {
            if (const std::exception_ptr current = std::current_exception(); current && !g_state.crashed) {
                try {
                    std::rethrow_exception(current);
                } catch (const std::exception& error) {
                    std::snprintf(g_state.message, sizeof(g_state.message), "%s", error.what());
                } catch (...) {
                }
            }
            CrashHere(AbortCode);
        }

#ifdef _MSC_VER
        // Sans lui, la bibliothèque C tue le processus sans passer par OnException.
        void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
            CrashHere(InvalidParameterCode);
        }
#endif

        void Copy(wchar_t (&destination)[MaxPath], const std::filesystem::path& path) {
            std::swprintf(destination, MaxPath, L"%ls", path.c_str());
        }
    }

    void InstallCrashHandler(const CrashHandlerDesc& desc) {
        if (g_state.requested) {
            return;
        }
        Copy(g_state.reportPrefix, desc.reportPrefix);
        Copy(g_state.logFile, desc.logFile);
        GetModuleFileNameW(nullptr, g_state.symbolPath, MaxPath);
        if (wchar_t* slash = std::wcsrchr(g_state.symbolPath, L'\\')) {
            *slash = L'\0'; // les .pdb sont à côté de l'exe
        }
        std::snprintf(g_state.title, sizeof(g_state.title), "%s", desc.title.c_str());
        g_state.showMessage = desc.showMessage;
        g_state.requested = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_state.written = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const HANDLE reporter = CreateThread(nullptr, 0, Reporter, nullptr, 0, &g_state.reporterThread);
        if (!g_state.requested || !g_state.written || !reporter) {
            return;
        }
        CloseHandle(reporter);
        ULONG reserve = 32 * 1024; // de quoi appeler OnException quand la pile du fil principal déborde
        SetThreadStackGuarantee(&reserve);
        SetUnhandledExceptionFilter(OnException);
        std::signal(SIGABRT, OnAbort);
#ifdef _MSC_VER
        _set_invalid_parameter_handler(OnInvalidParameter);
#endif
    }
}
