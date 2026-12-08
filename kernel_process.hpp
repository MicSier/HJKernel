#ifndef KERNEL_PROCESS_HPP
#define KERNEL_PROCESS_HPP

// Runs the user's kernel as a child process and talks to it over its stdin/stdout.
// Every message, in both directions, is a frame: "<tag> <length>\n" followed by <length> bytes.
// The kernel's stderr is inherited, so its logs end up next to Jupyter's.
//
// Interrupts: on POSIX the whole process group (bridge, kernel, whatever the kernel started) gets
// SIGINT; the bridge ignores it and the kernel decides what to do. Windows has no SIGINT for
// processes without a console, so there the kernel's process tree is killed and Jupyter restarts us.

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
    HANDLE in_w = NULL, out_r = NULL, job = NULL;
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

        // Everything the kernel starts lives in a job that dies with us.
        job = CreateJobObjectA(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        AssignProcessToJobObject(job, pi.hProcess);
        return ok;
    }

    void interrupt() { kill_all(); }
    void kill_all() { TerminateJobObject(job, 1); }

    // Closes the kernel's stdin and gives it two seconds to clean up and exit, then ends its process tree.
    void stop() {
        CloseHandle(in_w);
        WaitForSingleObject(pi.hProcess, 2000);
        kill_all();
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
            signal(SIGINT, SIG_DFL); // undo our SIG_IGN, the kernel decides how to handle interrupts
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
        signal(SIGINT, SIG_IGN);  // interrupts are for the kernel
        return true;
    }

    // Jupyter starts us as the leader of a new process group, so the group is us and the kernel's tree.
    void interrupt() { kill(0, SIGINT); }
    void kill_all() { kill(0, SIGKILL); }

    // Closes the kernel's stdin and gives it two seconds to clean up and exit, then ends the process group.
    void stop() {
        close(in_w);
        for (int i = 0; i < 200 && waitpid(pid, NULL, WNOHANG) == 0; i++) usleep(10000);
        kill_all();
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
