// Build script (https://github.com/tsoding/nob.h). Bootstrap once, then just run ./nob:
//
//     cc -o nob nob.c      (MSVC: cl nob.c)
//     ./nob                builds build/HJNKernel, build/ckernel and (not on Windows) build/hjhost
//     ./nob install        ... and registers the C kernel with Jupyter
//     ./nob test [ARGS]    ... and runs the tests with pytest, passing ARGS on (./nob test -k undo)
//     ./nob test --sanitize [ARGS]
//                          ... and runs them against a build with AddressSanitizer and UBSan, in build/sanitize/
//
// HJ_WERROR=1 makes compiler warnings in HJKernel's own files errors, as in CI.
// nob rebuilds itself whenever this file changes.
#define NOB_IMPLEMENTATION
#include "nob.h"

#define BUILD_DIR "build/"
#define SANITIZE_DIR BUILD_DIR "sanitize/"

#ifdef _WIN32
#  define EXE ".exe"
#  define WINDOWS 1
#else
#  define EXE ""
#  define WINDOWS 0
#endif

// MSVC only: where libzmq and cppzmq live (same paths as in HJNKernel.vcxproj).
#define ZMQ_INCLUDE    "C:/Users/48733/source/repos/libzmq/include"
#define CPPZMQ_INCLUDE "C:/Users/48733/source/repos/cppzmq"
#define ZMQ_LIB        "C:/Users/48733/source/repos/libzmq/build/lib/Debug/libzmq-v143-mt-gd-4_3_6.lib"

#if defined(_MSC_VER) && !defined(__clang__)
#  define MSVC 1
#else
#  define MSVC 0
#endif

// Flags for HJKernel's own files with gcc or clang: warnings, errors with HJ_WERROR, and the sanitizers.
static void own_flags(Cmd *cmd, bool sanitize)
{
    cmd_append(cmd, "-Wall", "-Wextra");
    if (getenv("HJ_WERROR")) cmd_append(cmd, "-Werror");
    // UBSan stops at its first report (it would print to stderr and go on, which for hjhost is the cell's output).
    if (sanitize) cmd_append(cmd, "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer");
}

// The first line git prints for args, run in this directory, or "" (no git, not a clone).
static const char *git(const char *args)
{
#if MSVC
    FILE *f = _popen(temp_sprintf("git %s 2>NUL", args), "r");
#else
    FILE *f = popen(temp_sprintf("git %s 2>/dev/null", args), "r");
#endif
    char line[4096] = "";
    if (!f) return "";
    if (!fgets(line, sizeof line, f)) line[0] = '\0';
#if MSVC
    _pclose(f);
#else
    pclose(f);
#endif
    line[strcspn(line, "\r\n")] = '\0';
    return temp_strdup(line);
}

// "-DNAME=\"value\"", value escaped for a C string (the command runs without a shell).
static const char *string_macro(const char *name, const char *value)
{
    String_Builder sb = {0};
    sb_appendf(&sb, "-D%s=\"", name);
    for (const char *c = value; *c; c++) {
        if (*c == '"' || *c == '\\') da_append(&sb, '\\');
        da_append(&sb, *c);
    }
    sb_append_cstr(&sb, "\"");
    sb_append_null(&sb);
    const char *macro = temp_strdup(sb.items);
    sb_free(sb);
    return macro;
}

// Which HJKernel this build is, for //%version and Jupyter's kernel_info: the commit, whether files differed from
// it, the branch, the clone it came from and that clone's GitHub remote (to compare with its main).
static void version_flags(Cmd *cmd)
{
    const char *remote = git("remote get-url origin");
    cmd_append(cmd, string_macro("HJ_COMMIT", git("rev-parse HEAD")),
               string_macro("HJ_CHANGED", git("status --porcelain --untracked-files=no")[0] ? "1" : ""),
               string_macro("HJ_BRANCH", git("rev-parse --abbrev-ref HEAD")),
               string_macro("HJ_SOURCE", git("rev-parse --show-toplevel")),
               string_macro("HJ_REMOTE", remote[0] ? remote : "https://github.com/MicSier/HJKernel"));
}

// Cell builds find include/hj.h in dir/include/, next to ckernel, so every build directory has a copy.
static bool copy_headers(const char *dir)
{
    const char *include = temp_sprintf("%sinclude", dir);
    return mkdir_if_not_exists(include) && copy_file("include/hj.h", temp_sprintf("%s/hj.h", include))
        && copy_file("include/hj_plot.h", temp_sprintf("%s/hj_plot.h", include))
        && copy_file("include/hj.c", temp_sprintf("%s/hj.c", include))
        && copy_file("include/hj_stb_image_write.h", temp_sprintf("%s/hj_stb_image_write.h", include));
}

// Builds dir/HJNKernel, dir/ckernel and (not on Windows) dir/hjhost and dir/libhj.so, and copies
// dir/include/hj.h.
static bool build(Cmd *cmd, const char *dir, bool sanitize)
{
    if (!copy_headers(dir)) return false;
#if MSVC
    (void)sanitize;
    cmd_append(cmd, "cl.exe", "/nologo", "/std:c++20", "/EHsc", "/W3",
               "/I", ZMQ_INCLUDE, "/I", CPPZMQ_INCLUDE);
    version_flags(cmd);
    cmd_append(cmd,
               temp_sprintf("/Fe:%sHJNKernel.exe", dir), temp_sprintf("/Fo:%s", dir),
               "HJNKernel.cpp", ZMQ_LIB);
    if (!cmd_run(cmd)) return false;
    cmd_append(cmd, "cl.exe", "/nologo", "/W3");
    version_flags(cmd);
    cmd_append(cmd, temp_sprintf("/Fe:%sckernel.exe", dir), temp_sprintf("/Fo:%s", dir), "ckernel.c");
    return cmd_run(cmd);
#else
    cmd_append(cmd, "c++", "-std=c++20");
    own_flags(cmd, sanitize);
    version_flags(cmd);
    cmd_append(cmd, "-o", temp_sprintf("%sHJNKernel", dir), "HJNKernel.cpp", "-lzmq");
    if (!cmd_run(cmd)) return false;
    cmd_append(cmd, "cc");
    own_flags(cmd, sanitize);
    version_flags(cmd);
    cmd_append(cmd, "-o", temp_sprintf("%sckernel", dir), "ckernel.c");
    if (!cmd_run(cmd)) return false;
#  ifndef _WIN32
    // The process that runs statement cells; ckernel finds it next to itself.
    cmd_append(cmd, "cc");
    own_flags(cmd, sanitize);
    cmd_append(cmd, "-o", temp_sprintf("%shjhost", dir), "hjhost.c", "-ldl");
    if (!cmd_run(cmd)) return false;
    // Prints what dwarf.c reads from a library's debug information.
    cmd_append(cmd, "cc");
    own_flags(cmd, sanitize);
    cmd_append(cmd, "-o", temp_sprintf("%shj_dwarf", dir), "tools/hj_dwarf.c");
    if (!cmd_run(cmd)) return false;
#    ifdef __linux__
    // hj sync: a notebook as a C program. It includes ckernel.c, whose rules for cells it follows.
    cmd_append(cmd, "cc");
    own_flags(cmd, sanitize);
    version_flags(cmd);
    cmd_append(cmd, "-o", temp_sprintf("%shj", dir), "tools/hj.c");
    if (!cmd_run(cmd)) return false;
#    endif
    // hj.h's implementation, which every cell links. Cells are not built with the sanitizers, so neither
    // is it: tests/test_display.py builds it into a sanitized program instead.
    cmd_append(cmd, "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC"); // the same figures on every machine
    own_flags(cmd, false);
#    ifdef __APPLE__
    cmd_append(cmd, "-Wl,-install_name,@rpath/libhj.so");
#    else
    cmd_append(cmd, "-Wl,-soname,libhj.so");
#    endif
    cmd_append(cmd, "-o", temp_sprintf("%slibhj.so", dir), "include/hj.c", "-lm");
    if (!cmd_run(cmd)) return false;
#  endif
    return true;
#endif
}

// Writes build/kernelspec/kernel.json with absolute paths and runs `jupyter kernelspec install`.
static bool install_kernelspec(Cmd *cmd)
{
    String_Builder root = {0}; // current directory, escaped for JSON
    for (const char *c = get_current_dir_temp(); *c; c++) {
        if (*c == '\\') da_append(&root, '\\');
        da_append(&root, *c);
    }
    sb_append_null(&root);

    String_Builder json = {0};
    sb_appendf(&json,
        "{\n"
        "  \"argv\": [\"%s/" BUILD_DIR "HJNKernel" EXE "\", \"{connection_file}\", \"%s/" BUILD_DIR "ckernel" EXE "\"],\n"
        "  \"display_name\": \"C\",\n"
        "  \"language\": \"c\",\n"
        "  \"interrupt_mode\": \"message\",\n"
        "  \"metadata\": {\"debugger\": true}\n" // JupyterLab's bug icon, for the Variables panel
        "}\n", root.items, root.items);

    if (!mkdir_if_not_exists(BUILD_DIR "kernelspec")) return false;
    if (!write_entire_file(BUILD_DIR "kernelspec/kernel.json", json.items, json.count)) return false;
    cmd_append(cmd, "jupyter", "kernelspec", "install", "--user", "--name", "c", BUILD_DIR "kernelspec");
    return cmd_run(cmd);
}

#ifndef _WIN32
// Sanitizer reports go to files SANITIZE_DIR/report.<pid>, from every process of the sanitized build. A
// cell's own crash stays a plain signal (handle_*=0), as the tests expect.
static void report_to_files(void)
{
    File_Paths names = {0};
    read_entire_dir(SANITIZE_DIR, &names);
    for (size_t i = 0; i < names.count; i++)
        if (strncmp(names.items[i], "report.", 7) == 0) delete_file(temp_sprintf(SANITIZE_DIR "%s", names.items[i]));
    const char *options = temp_sprintf("log_path=%s/" SANITIZE_DIR "report:print_stacktrace=1:handle_segv=0:"
                                       "handle_sigbus=0:handle_sigfpe=0:handle_sigill=0:handle_abort=0",
                                       get_current_dir_temp());
    setenv("ASAN_OPTIONS", options, 1);
    setenv("UBSAN_OPTIONS", options, 1);
    setenv("HJ_BUILD", SANITIZE_DIR, 1);
}

// Prints the reports the sanitized processes wrote; false if there were any.
static bool no_reports(void)
{
    File_Paths names = {0};
    bool none = read_entire_dir(SANITIZE_DIR, &names);
    for (size_t i = 0; i < names.count; i++) {
        if (strncmp(names.items[i], "report.", 7) != 0) continue;
        String_Builder report = {0};
        read_entire_file(temp_sprintf(SANITIZE_DIR "%s", names.items[i]), &report);
        nob_log(ERROR, "sanitizer report " SANITIZE_DIR "%s:\n%.*s", names.items[i], (int)report.count, report.items);
        sb_free(report);
        none = false;
    }
    return none;
}
#endif

// Runs tests/ with pytest in $PYTHON (default python3). -ra lists every test that did not pass, with the
// reason for each skip; arguments after "test" go to pytest.
static bool run_tests(Cmd *cmd, int argc, char **argv, bool sanitize)
{
    const char *python = getenv("PYTHON");
#ifdef _WIN32
    if (!python) python = "python";
#else
    if (!python) python = "python3";
    if (sanitize) report_to_files();
#endif
    cmd_append(cmd, python, "-m", "pytest", "tests", "-ra");
    for (int i = 2; i < argc; i++)
        if (strcmp(argv[i], "--sanitize") != 0) cmd_append(cmd, argv[i]);
    bool ok = cmd_run(cmd);
#ifndef _WIN32
    if (sanitize && !no_reports()) ok = false;
#endif
    return ok;
}

int main(int argc, char **argv)
{
    GO_REBUILD_URSELF(argc, argv);

    if (!mkdir_if_not_exists(BUILD_DIR)) return 1;

    bool test = argc > 1 && strcmp(argv[1], "test") == 0, sanitize = false;
    for (int i = 2; test && i < argc; i++) sanitize |= strcmp(argv[i], "--sanitize") == 0;
    if (sanitize && WINDOWS) {
        nob_log(ERROR, "--sanitize needs gcc or clang on Linux or macOS");
        return 1;
    }

    Cmd cmd = {0};
    if (!build(&cmd, BUILD_DIR, false)) return 1;
    if (sanitize && (!mkdir_if_not_exists(SANITIZE_DIR) || !build(&cmd, SANITIZE_DIR, true))) return 1;
    if (argc > 1 && strcmp(argv[1], "install") == 0) {
        if (!install_kernelspec(&cmd)) return 1;
#ifdef __linux__
        nob_log(INFO, "JupyterLab's File > Save and Export Notebook As > Executable Script gives the program of hj sync after: pip install ./tools/nbconvert");
#endif
    }
    if (test && !run_tests(&cmd, argc, argv, sanitize)) return 1;
    return 0;
}
