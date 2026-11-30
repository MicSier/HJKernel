#ifndef KERNEL_PROCESS_HPP
#define KERNEL_PROCESS_HPP

// Runs the user's kernel as a child process and talks to it over its stdin/stdout.
// Every message, in both directions, is a frame: "<tag> <length>\n" followed by <length> bytes.
// The kernel's stderr is inherited, so its logs end up next to Jupyter's.

#include <cstdlib>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>
#endif

struct KernelProcess {
#ifdef _WIN32
    HANDLE in_w = NULL, out_r = NULL;
    PROCESS_INFORMATION pi = {};

    // argv is null-terminated; argv[0] is looked up on PATH.
    bool start(char** argv) {
        std::string cmdline;
        for (char** a = argv; *a; a++) {
            if (!cmdline.empty()) cmdline += ' ';
            cmdline += '"';
            for (const char* c = *a; *c; c++) {
                if (*c == '"') cmdline += '\\';
                cmdline += *c;
            }
            cmdline += '"';
        }

        SECURITY_ATTRIBUTES sa{ sizeof(sa), NULL, TRUE };
        HANDLE in_r, out_w;
        if (!CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&in_r, &in_w, &sa, 0)) return false;
        SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_r;
        si.hStdOutput = out_w;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        BOOL ok = CreateProcessA(NULL, &cmdline[0], NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
        CloseHandle(in_r);
        CloseHandle(out_w);
        return ok;
    }

    void stop() {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        CloseHandle(in_w);
        CloseHandle(out_r);
    }

    bool write_all(const char* p, size_t n) {
        DWORD done = 0;
        for (; n > 0; p += done, n -= done)
            if (!WriteFile(in_w, p, (DWORD)n, &done, NULL)) return false;
        return true;
    }

    bool read_exact(char* p, size_t n) {
        DWORD done = 0;
        for (; n > 0; p += done, n -= done)
            if (!ReadFile(out_r, p, (DWORD)n, &done, NULL) || done == 0) return false;
        return true;
    }
#else
    int in_w = -1, out_r = -1;
    pid_t pid = -1;

    // argv is null-terminated; argv[0] is looked up on PATH.
    bool start(char** argv) {
        int in[2], out[2];
        if (pipe(in) != 0 || pipe(out) != 0) return false;
        pid = fork();
        if (pid < 0) return false;
        if (pid == 0) {
            dup2(in[0], 0);
            dup2(out[1], 1);
            close(in[0]); close(in[1]); close(out[0]); close(out[1]);
            execvp(argv[0], argv);
            perror(argv[0]);
            _exit(127);
        }
        close(in[0]);
        close(out[1]);
        in_w = in[1];
        out_r = out[0];
        signal(SIGPIPE, SIG_IGN); // writing to a dead kernel must not kill us
        return true;
    }

    void stop() {
        close(in_w);
        close(out_r);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }

    bool write_all(const char* p, size_t n) {
        for (ssize_t done = 0; n > 0; p += done, n -= done)
            if ((done = write(in_w, p, n)) <= 0) return false;
        return true;
    }

    bool read_exact(char* p, size_t n) {
        for (ssize_t done = 0; n > 0; p += done, n -= done)
            if ((done = read(out_r, p, n)) <= 0) return false;
        return true;
    }
#endif

    bool write_frame(const std::string& tag, const std::string& payload) {
        std::string frame = tag + " " + std::to_string(payload.size()) + "\n" + payload;
        return write_all(frame.data(), frame.size());
    }

    // Returns false when the kernel closed its stdout (exited) or sent garbage.
    bool read_frame(std::string& tag, std::string& payload) {
        std::string header;
        char c;
        do {
            if (!read_exact(&c, 1)) return false;
            header += c;
        } while (c != '\n');
        size_t space = header.find(' ');
        if (space == std::string::npos) return false;
        tag = header.substr(0, space);
        payload.assign(std::strtoul(header.c_str() + space + 1, NULL, 10), '\0');
        return payload.empty() || read_exact(&payload[0], payload.size());
    }
};

#endif // KERNEL_PROCESS_HPP
