#!/usr/bin/env python3
"""Compile and run the PS5 browser auto-close unit test on the host."""

import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

STUB_HEADER = """#pragma once
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>

#define CTL_KERN 1
#define KERN_PROC 14
#define KERN_PROC_PROC 8

struct kinfo_proc {
    int ki_structsize;
    pid_t ki_pid;
    char ki_comm[20];
    char ki_tdname[20];
};

int sysctl(int *mib, unsigned int miblen, void *oldp, size_t *oldlenp,
           const void *newp, size_t newlen);
int sceKernelLoadStartModule(const char *path, size_t args, const void *argp,
                             uint32_t flags, const void *pOpt, int *pRes);
intptr_t kernel_dynlib_dlsym(int pid, uint32_t handle, const char *sym);
int sceUserServiceInitialize(const void *params);
int sceUserServiceGetForegroundUser(int *userId);
int sceUserServiceGetInitialUser(int *userId);
void wkal_test_sleep_ms(unsigned int ms);
"""


def main():
    compiler = (shutil.which(os.environ.get("HOST_CC", "cc"))
                or shutil.which("clang") or shutil.which("gcc"))
    if not compiler:
        raise SystemExit("A native C compiler is required.")

    with tempfile.TemporaryDirectory(prefix="wkal-browser-close-") as directory:
        with open(os.path.join(directory, "browser_close_test_stubs.h"), "w", encoding="utf-8") as f:
            f.write(STUB_HEADER)

        binary = os.path.join(directory, "test-browser-close")
        subprocess.run(
            [
                compiler,
                "-DWKAL_BROWSER_CLOSE_HOST_TEST",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I" + directory,
                "-I" + os.path.join(ROOT, "include"),
                os.path.join(ROOT, "src", "browser_close.c"),
                os.path.join(ROOT, "src", "proc_find.c"),
                os.path.join(ROOT, "tools", "test_browser_close.c"),
                "-o",
                binary,
            ],
            check=True,
        )
        subprocess.run([binary], check=True)

    print("Browser close checks passed: process detection, ShellUIUtil URI launch, user fallback and guardrails.")


if __name__ == "__main__":
    sys.exit(main())
