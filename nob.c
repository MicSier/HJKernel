// Build script (https://github.com/tsoding/nob.h). Bootstrap once, then just run ./nob:
//
//     cc -o nob nob.c      (MSVC: cl nob.c)
//     ./nob
//
// nob rebuilds itself whenever this file changes.
#define NOB_IMPLEMENTATION
#include "nob.h"

#define BUILD_DIR "build/"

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

int main(int argc, char **argv)
{
    GO_REBUILD_URSELF(argc, argv);

    if (!mkdir_if_not_exists(BUILD_DIR)) return 1;

    Cmd cmd = {0};
    if (!build_bridge(&cmd)) return 1;
    return 0;
}
