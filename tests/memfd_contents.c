// Check restoration of the contents of memfds that were resized, sparse, mapped
// or opened twice.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "testlib.h"

#define BIG (1L << 32)

enum { GROWN, SHRUNK, EMPTY, SPARSE, PARTIAL, MAPPED, DUPED, NB };
static const char *names[NB] = {"grown", "shrunk", "empty", "sparse", "partial", "mapped", "duped"};
static int fds[NB];

static void put(int fd, const char *s, off_t off) {
    assert(pwrite(fd, s, strlen(s), off) == (ssize_t)strlen(s));
}

static void show(const char *when) {
    for (int i = 0; i < NB; i++) {
        struct stat st;
        char start[5] = {0}, end[5] = {0};
        assert(fstat(fds[i], &st) == 0);
        pread(fds[i], start, 4, 0);
        if (st.st_size >= 4)
            pread(fds[i], end, 4, st.st_size - 4);
        for (int j = 0; j < 4; j++) {
            if (!start[j]) start[j] = '.';
            if (!end[j]) end[j] = '.';
        }
        tprintf("%s %s: size=%lld start=%s end=%s offset=%lld small=%d\n", when, names[i],
                (long long)st.st_size, start, end, (long long)lseek(fds[i], 0, SEEK_CUR),
                st.st_blocks < 100);
    }
}

int main() {
    for (int i = 0; i < NB; i++) {
        fds[i] = memfd_create(names[i], MFD_CLOEXEC);
        assert(fds[i] >= 0);
        if (i == EMPTY)
            continue;
        assert(ftruncate(fds[i], (i == SPARSE) ? BIG : 12288) == 0);
        put(fds[i], "AAAA", 0);
        put(fds[i], "ZZZZ", ((i == SPARSE) ? BIG : 12288) - 4);
        lseek(fds[i], i, SEEK_SET);
    }
    char *partial = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fds[PARTIAL], 0);
    char *mapped = mmap(NULL, 12288, PROT_READ | PROT_WRITE, MAP_SHARED, fds[MAPPED], 0);
    assert(partial != MAP_FAILED && mapped != MAP_FAILED);
    int dup_fd = dup(fds[DUPED]);

    sdl_init();

    sdl_frame();
    sdl_frame(); /* State saved here */

    show("after save");

    sdl_frame();

    assert(ftruncate(fds[GROWN], 20000) == 0);
    assert(ftruncate(fds[SHRUNK], 100) == 0);
    put(fds[EMPTY], "not empty", 0);
    put(fds[SPARSE], "BBBB", 0);
    put(fds[SPARSE], "BBBB", BIG - 4);
    memcpy(partial, "BBBB", 4);
    put(fds[PARTIAL], "BBBB", 12284);
    memcpy(mapped, "BBBB", 4);
    memcpy(mapped + 12284, "BBBB", 4);
    put(dup_fd, "BBBB", 0);
    for (int i = 0; i < NB; i++)
        lseek(fds[i], 50, SEEK_SET);

    show("changed");
    tprintf("mapped memory: %.4s %.4s\n", partial, mapped);

    sdl_frame(); /* State loaded here */

    sdl_quit();
    return 0;
}
