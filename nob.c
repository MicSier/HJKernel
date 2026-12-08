// Build script (https://github.com/tsoding/nob.h). Bootstrap once, then just run ./nob:
//
//     cc -o nob nob.c      (MSVC: cl nob.c)
//     ./nob                builds build/HJNKernel, build/ckernel and (not on Windows) build/hjhost
//     ./nob install        ... and registers the C kernel with Jupyter
//     ./nob test [ARGS]    ... and runs the tests with pytest, passing ARGS on (./nob test -k undo)
//
// nob rebuilds itself whenever this file changes.
#define NOB_IMPLEMENTATION
#include "nob.h"

#define BUILD_DIR "build/"

#ifdef _WIN32
#  define EXE ".exe"
#else
#  define EXE ""
#endif

// MSVC only: where libzmq and cppzmq live (same paths as in HJNKernel.vcxproj).
#define ZMQ_INCLUDE    "C:/Users/48733/source/repos/libzmq/include"
#define CPPZMQ_INCLUDE "C:/Users/48733/source/repos/cppzmq"
#define ZMQ_LIB        "C:/Users/48733/source/repos/libzmq/build/lib/Debug/libzmq-v143-mt-gd-4_3_6.lib"

static bool build_bridge(Cmd *cmd)
{
#if defined(_MSC_VER) && !defined(__clang__)
    cmd_append(cmd, "cl.exe", "/nologo", "/std:c++20", "/EHsc", "/W3",
               "/I", ZMQ_INCLUDE, "/I", CPPZMQ_INCLUDE,
               "/Fe:" BUILD_DIR "HJNKernel.exe", "/Fo:" BUILD_DIR,
               "HJNKernel.cpp", ZMQ_LIB);
#else
    cmd_append(cmd, "c++", "-std=c++20", "-Wall", "-Wextra",
               "-o", BUILD_DIR "HJNKernel", "HJNKernel.cpp", "-lzmq");
#endif
    return cmd_run(cmd);
}

static bool build_ckernel(Cmd *cmd)
{
#if defined(_MSC_VER) && !defined(__clang__)
    cmd_append(cmd, "cl.exe", "/nologo", "/W3", "/Fe:" BUILD_DIR "ckernel.exe", "/Fo:" BUILD_DIR, "ckernel.c");
#else
    cmd_append(cmd, "cc", "-Wall", "-Wextra", "-o", BUILD_DIR "ckernel", "ckernel.c");
#endif
    if (!cmd_run(cmd)) return false;
#ifndef _WIN32
    // The process that runs statement cells; ckernel finds it next to itself.
    cmd_append(cmd, "cc", "-Wall", "-Wextra", "-o", BUILD_DIR "hjhost", "hjhost.c", "-ldl");
    if (!cmd_run(cmd)) return false;
#endif
    return true;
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
        "  \"interrupt_mode\": \"message\"\n"
        "}\n", root.items, root.items);

    if (!mkdir_if_not_exists(BUILD_DIR "kernelspec")) return false;
    if (!write_entire_file(BUILD_DIR "kernelspec/kernel.json", json.items, json.count)) return false;
    cmd_append(cmd, "jupyter", "kernelspec", "install", "--user", "--name", "c", BUILD_DIR "kernelspec");
    return cmd_run(cmd);
}

// Runs tests/ with pytest in $PYTHON (default python3). -ra lists every test that did not pass, with the
// reason for each skip; arguments after "test" go to pytest.
static bool run_tests(Cmd *cmd, int argc, char **argv)
{
    const char *python = getenv("PYTHON");
#ifdef _WIN32
    if (!python) python = "python";
#else
    if (!python) python = "python3";
#endif
    cmd_append(cmd, python, "-m", "pytest", "tests", "-ra");
    for (int i = 2; i < argc; i++) cmd_append(cmd, argv[i]);
    return cmd_run(cmd);
}

int main(int argc, char **argv)
{
    GO_REBUILD_URSELF(argc, argv);

    if (!mkdir_if_not_exists(BUILD_DIR)) return 1;

    Cmd cmd = {0};
    if (!build_bridge(&cmd)) return 1;
    if (!build_ckernel(&cmd)) return 1;
    if (argc > 1 && strcmp(argv[1], "install") == 0 && !install_kernelspec(&cmd)) return 1;
    if (argc > 1 && strcmp(argv[1], "test") == 0 && !run_tests(&cmd, argc, argv)) return 1;
    return 0;
}
