#include "Platform/CrashHandler.hpp"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>

#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>

namespace Flux::Platform {
    namespace {
        constexpr std::size_t MaxPath = 1024;

        // Prêt d'avance, dans des tampons fixes : un gestionnaire de signal n'a pas le droit d'allouer.
        struct State
        {
            char reportPrefix[MaxPath]{};
            char logFile[MaxPath]{};
            char title[256]{};
            char message[512]{};
            char line[2048]{};
            std::atomic<bool> installed = false;
            std::atomic<bool> crashed = false;
        };
        State g_state;
        alignas(16) char g_signalStack[64 * 1024]; // pile débordée : celle du fil ne sert plus

        void Append(int file, const char* text, std::size_t size) {
            while (size > 0) {
                const ssize_t count = write(file, text, size);
                if (count <= 0) {
                    return;
                }
                text += count;
                size -= static_cast<std::size_t>(count);
            }
        }

        void Append(int file, const char* text) {
            Append(file, text, std::strlen(text));
        }

        const char* Describe(int signal) {
            switch (signal) {
                case SIGSEGV: return "accès à une adresse interdite";
                case SIGBUS: return "accès mémoire mal aligné ou hors du fichier";
                case SIGFPE: return "division entière par zéro";
                case SIGILL: return "instruction inconnue du processeur";
                default: return "arrêt demandé par le programme (abort, assertion ou exception C++ jamais attrapée)";
            }
        }

        void AppendLogEnd(int file) {
            const int log = open(g_state.logFile, O_RDONLY | O_CLOEXEC);
            if (log < 0) {
                return;
            }
            Append(file, "\nFin du journal :\n");
            static char text[8192];
            const off_t size = lseek(log, 0, SEEK_END);
            const off_t start = size > static_cast<off_t>(sizeof(text)) ? size - static_cast<off_t>(sizeof(text)) : 0;
            lseek(log, start, SEEK_SET);
            const ssize_t count = read(log, text, sizeof(text));
            close(log);
            // À partir d'une ligne entière.
            ssize_t first = 0;
            while (start > 0 && first < count && text[first++] != '\n') {
            }
            if (count > first) {
                Append(file, text + first, static_cast<std::size_t>(count - first));
            }
        }

        void OnSignal(int signal, siginfo_t* info, void*) {
            // Remis par défaut (SA_RESETHAND) : au retour ou au prochain signal, le système finit comme sans nous (core).
            if (!g_state.crashed.exchange(true)) {
                std::tm time{};
                const std::time_t now = std::time(nullptr);
                localtime_r(&now, &time);
                char date[32];
                std::strftime(date, sizeof(date), "%Y-%m-%d-%H%M%S", &time);
                std::snprintf(g_state.line, sizeof(g_state.line), "%s%s.txt", g_state.reportPrefix, date);
                const int file = open(g_state.line, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
                if (file >= 0) {
                    std::strftime(date, sizeof(date), "%d/%m/%Y à %H:%M:%S", &time);
                    std::snprintf(g_state.line, sizeof(g_state.line), "%s a planté le %s.\nErreur : %s (signal %d), adresse %p\n",
                                  g_state.title, date, Describe(signal), signal, signal == SIGABRT ? nullptr : info->si_addr);
                    Append(file, g_state.line);
                    if (g_state.message[0] != '\0') {
                        std::snprintf(g_state.line, sizeof(g_state.line), "Message : %s\n", g_state.message);
                        Append(file, g_state.line);
                    }
                    Append(file, "\nPile des appels (le plus récent d'abord) :\n");
                    void* frames[64];
                    backtrace_symbols_fd(frames, backtrace(frames, 64), file);
                    AppendLogEnd(file);
                    close(file);
                }
            }
            raise(signal);
        }

        [[noreturn]] void OnTerminate() {
            if (const std::exception_ptr current = std::current_exception()) {
                try {
                    std::rethrow_exception(current);
                } catch (const std::exception& error) {
                    std::snprintf(g_state.message, sizeof(g_state.message), "%s", error.what());
                } catch (...) {
                }
            }
            std::abort();
        }
    }

    void InstallCrashHandler(const CrashHandlerDesc& desc) {
        if (g_state.installed.exchange(true)) {
            return;
        }
        std::snprintf(g_state.reportPrefix, sizeof(g_state.reportPrefix), "%s", desc.reportPrefix.c_str());
        std::snprintf(g_state.logFile, sizeof(g_state.logFile), "%s", desc.logFile.c_str());
        std::snprintf(g_state.title, sizeof(g_state.title), "%s", desc.title.c_str());
        // Le premier appel charge une bibliothèque : maintenant plutôt que pendant un plantage.
        void* warmUp[1];
        backtrace(warmUp, 1);
        stack_t stack{};
        stack.ss_sp = g_signalStack;
        stack.ss_size = sizeof(g_signalStack);
        sigaltstack(&stack, nullptr);
        struct sigaction action{};
        action.sa_sigaction = OnSignal;
        action.sa_flags = static_cast<int>(SA_SIGINFO | SA_ONSTACK | SA_RESETHAND);
        sigemptyset(&action.sa_mask);
        for (const int signal : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT}) {
            sigaction(signal, &action, nullptr);
        }
        std::set_terminate(OnTerminate);
    }
}
