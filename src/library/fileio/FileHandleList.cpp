/*
    Copyright 2015-2026 Clément Gallet <clement.gallet@ens-lyon.org>

    This file is part of libTAS.

    libTAS is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    libTAS is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with libTAS.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "FileHandleList.h"
#include "FileHandle.h"
#include "FileDescriptorManip.h"
#include "SaveFile.h"
#include "SaveFileList.h"

#include "logging.h"
#include "Profiler.h"
#include "Utils.h"
#include "GlobalState.h"
#include "global.h"
#ifdef __linux__
#include "inputs/evdev.h"
#include "inputs/jsdev.h"
#endif

#include <algorithm> // std::min, std::all_of
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <forward_list>
#include <mutex>
#include <unistd.h> // lseek
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/sysmacros.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <sys/vfs.h> // fstatfs
#include <linux/magic.h> // HUGETLBFS_MAGIC
#include "checkpoint/MemArea.h"
#include "checkpoint/ProcSelfMaps.h"
#endif

namespace libtas {

namespace FileHandleList {

/* Constructing this (as well as other elements elsewhere as local-scope static
 * pointer. This forces the list to be constructed when we need it
 * (a bit like the Singleton pattern). If we simply declare the list as a
 * static variable, then we will be using it before it has time to be
 * constructed (because some other libraries will initialize and open some files),
 * resulting in a crash. Also, we allocate it dynamically and never free it, so
 * that it has a chance to survive every other game code that may use it.
 */
std::forward_list<FileHandle>& getFileList() {
    static std::forward_list<FileHandle>* filehandles = new std::forward_list<FileHandle>;
    return *filehandles;
}

std::pair<int, int> createPipe(int flags) {
    int fds[2];
#ifdef __linux__
    if (pipe2(fds, flags) != 0)
#else
    if (pipe(fds) != 0)
#endif
        return std::make_pair(-1, -1);

    fcntl(fds[1], F_SETFL, O_NONBLOCK);
    getFileList().emplace_front("", fds);
    return std::make_pair(fds[0], fds[1]);
}

int fdFromFile(const char* file)
{
    return fdFromFile(file, 0, 0);
}

int fdFromFile(const char* file, dev_t device, ino_t inode)
{
    auto& filehandles = getFileList();

    int fallback_fd = -1;
    bool multiple_matches = false;

    for (const FileHandle &fh : filehandles) {
        if (fh.type == FileHandle::FILE_PIPE)
            continue;
        if (0 == strcmp(fh.fileName, file)) {
            if (inode != 0 && fh.inode == inode && (device == 0 || fh.device == device)) {
                return fh.fds[0];
            }
            if (fallback_fd == -1) {
                fallback_fd = fh.fds[0];
            }
            else {
                multiple_matches = true;
            }
        }
    }

    if (!multiple_matches) {
        return fallback_fd;
    }

    return -1;
}

const FileHandle& fileHandleFromFd(int fd)
{
    auto& filehandles = getFileList();

    static FileHandle fh_zero;

    for (const FileHandle &fh : filehandles) {
        if (fh.fds[0] == fd)
            return fh;
        if ((fh.type == FileHandle::FILE_PIPE) && (fh.fds[1] == fd))
            return fh;
    }
    return fh_zero;
}

void updateAllFiles()
{
    PROFILE_SCOPE("File Handles", PROFILER_INFO_FRAME);

    GlobalNative gn;

    auto& filehandles = getFileList();
    filehandles.clear();

    struct dirent *dp;

    DIR *dir = opendir("/proc/self/fd/");
    if (dir == nullptr) {
        LOG(LL_ERROR, LCF_FILEIO, "Could not open /proc/self/fd/ to enumerate file descriptors");
        return;
    }

    int dir_fd = dirfd(dir);
    
    while ((dp = readdir(dir))) {
        if (dp->d_type != DT_LNK)
            continue;

        int fd = std::atoi(dp->d_name);
        
        /* Skip own dir file descriptor */
        if (fd == dir_fd)
            continue;

        struct stat fd_stat;
        bool has_identity = false;
        if (fstat(fd, &fd_stat) == 0) {
            has_identity = true;
        }

        /* Get symlink */
        char buf[1024] = {};
        ssize_t buf_size = readlinkat(dir_fd, dp->d_name, buf, 1024);
        if (buf_size == -1) {
            LOG(LL_WARN, LCF_FILEIO, "Cound not get symlink to file fd %d", fd);
        }
        else if (buf_size == 1024) {
            /* Truncation occured */
            buf[1023] = '\0';
            LOG(LL_WARN, LCF_FILEIO, "Adding file with fd %d to file handle list failed because symlink was truncated: %s", fd, buf);
        }
        else {
            if (0 == strncmp(buf, "pipe:", 5)) {
                /* Find which end of the pipe are we processing */
                int fd_flags = fcntl(fd, F_GETFL);
                bool is_write_end = (fd_flags != -1) ?
                    ((fd_flags & O_ACCMODE) == O_WRONLY) :
                    (0 == faccessat(dir_fd, dp->d_name, W_OK, AT_SYMLINK_NOFOLLOW));
                int end = is_write_end ? 1 : 0;

                /* Check if the pipe was already added from the other end */
                bool pipe_already_pushed = false;

                for (FileHandle &fh : filehandles) {
                    if ((fh.type == FileHandle::FILE_PIPE) && (0 == strcmp(fh.fileName, buf)) && (fh.fds[end] == -1)) {
                        fh.fds[end] = fd;
                        pipe_already_pushed = true;
                        break;
                    }
                }
                
                /* Otherwise, append the pipe with this fd, and maybe fill the
                 * other fd later. The same end of a pipe may be opened with
                 * several file descriptors (e.g. stdout and stderr), so each
                 * duplicate gets its own entry, so that it is not closed
                 * when loading a state. */
                if (!pipe_already_pushed) {
                    int fds[2] = {-1, -1};
                    fds[end] = fd;
                    filehandles.emplace_front(buf, fds);
                }
            }
            else if (0 == strncmp(buf, "socket:", 7))
                filehandles.emplace_front(buf, fd, FileHandle::FILE_SOCKET);
            else if (0 == strncmp(buf, "/dev/", 5))
                filehandles.emplace_front(buf, fd, FileHandle::FILE_DEVICE);
            else if (0 == strncmp(buf, "/memfd:", 7))
                filehandles.emplace_front(buf, fd, FileHandle::FILE_MEMFD);
            else if (0 == strncmp(buf, "/dmabuf:", 8))
                filehandles.emplace_front(buf, fd, FileHandle::FILE_SPECIAL);
            else if (buf[0] == '/')
                filehandles.emplace_front(buf, fd, FileHandle::FILE_REGULAR);
            else
                filehandles.emplace_front(buf, fd, FileHandle::FILE_SPECIAL);

            if (!filehandles.empty() && has_identity) {
                filehandles.front().device = fd_stat.st_dev;
                filehandles.front().inode = fd_stat.st_ino;
            }
        }
    }
    closedir(dir);
}

#ifdef __linux__
/* Is the whole memfd mapped as shared? If so, its contents are saved and
 * restored with the memory of the game. */
static bool isMemfdMapped(const FileHandle &fh)
{
    ProcSelfMaps maps;
    Area area;
    while (maps.getNextArea(&area)) {
        if ((area.flags & Area::AREA_MEMFD) && (area.flags & Area::AREA_SHARED) &&
            (area.inodenum == fh.inode) && (makedev(area.devmajor, area.devminor) == fh.device) &&
            (area.offset == 0) && (static_cast<off_t>(area.size) >= fh.size))
            return true;
    }
    return false;
}

/* Is the memfd a savefile? Compare the files and not the file descriptors,
 * because the game may have duplicated the one of the savefile. */
static bool isMemfdSaveFile(const FileHandle &fh)
{
    for (auto it = SaveFileList::begin(); it != SaveFileList::end(); it++) {
        const int fd = (*it)->fd;

        /* Closed and removed, or using our custom stream without a real fd */
        if ((fd == 0) || (fd >= FIRST_SAVEFILE_STREAM_FD))
            continue;

        struct stat fd_stat;
        if ((fstat(fd, &fd_stat) == 0) && (fd_stat.st_ino == fh.inode) && (fd_stat.st_dev == fh.device))
            return true;
    }
    return false;
}

/* Copy the contents of a memfd that is only accessible from its file
 * descriptor. The copy is in the game memory, so it is part of the savestate. */
static void saveMemfdContents(FileHandle &fh)
{
    const int fd = fh.fds[0];

    /* An empty memfd has no contents, but its size is still recovered */
    if (fh.size < 0)
        return;

    /* Savefiles are saved in their own areas */
    if (isMemfdSaveFile(fh))
        return;

    /* Skip the ones that we could not write back. This is also how another
     * process usually shares a memfd with the game. */
    int flags = fcntl(fd, F_GETFL);
    if ((flags == -1) || ((flags & O_ACCMODE) != O_RDWR))
        return;

    int seals = fcntl(fd, F_GET_SEALS);
    if ((seals != -1) && (seals & F_SEAL_WRITE))
        return;

    struct statfs fs;
    if ((fstatfs(fd, &fs) == -1) || (static_cast<unsigned long>(fs.f_type) == HUGETLBFS_MAGIC))
        return;

    /* Several file descriptors can refer to the same memfd */
    for (const FileHandle &other : getFileList()) {
        if (other.memfdContents && (other.inode == fh.inode) && (other.device == fh.device))
            return;
    }

    if (isMemfdMapped(fh))
        return;

    /* Zeroed memory, so that holes don't need to be read */
    char* contents = static_cast<char*>(std::calloc(fh.size ? fh.size : 1, 1));
    if (!contents) {
        LOG(LL_ERROR, LCF_FILEIO, "Could not allocate %jd bytes to save memfd %s (fd=%d)", static_cast<intmax_t>(fh.size), fh.fileName, fd);
        return;
    }

    off_t pos = 0;
    while (pos < fh.size) {
        /* Seeking changes the offset, which is set back below */
        pos = lseek(fd, pos, SEEK_DATA);
        if (pos == -1)
            break; // no more data

        off_t end = lseek(fd, pos, SEEK_HOLE);
        if ((end == -1) || (end > fh.size))
            end = fh.size;

        while (pos < end) {
            ssize_t ret = pread(fd, contents + pos, end - pos, pos);
            if ((ret == -1) && (errno == EINTR))
                continue;
            if (ret <= 0) {
                LOG(LL_ERROR, LCF_FILEIO, "Could not save the contents of memfd %s (fd=%d)", fh.fileName, fd);
                std::free(contents);
                lseek(fd, fh.fileOffset, SEEK_SET);
                return;
            }
            pos += ret;
        }
    }

    lseek(fd, fh.fileOffset, SEEK_SET);
    fh.memfdContents = contents;
    LOG(LL_DEBUG, LCF_FILEIO, "Save %jd bytes of memfd %s (fd=%d)", static_cast<intmax_t>(fh.size), fh.fileName, fd);
}

static void restoreMemfdContents(const FileHandle &fh)
{
    const int fd = fh.fds[0];

    /* The file descriptor may have been closed or reused since the savestate */
    struct stat fd_stat;
    if ((fstat(fd, &fd_stat) == -1) || (fd_stat.st_ino != fh.inode) || (fd_stat.st_dev != fh.device)) {
        LOG(LL_WARN, LCF_FILEIO, "Memfd %s (fd=%d) is not opened anymore, could not restore its contents", fh.fileName, fd);
        return;
    }

    if ((fd_stat.st_size != fh.size) && (ftruncate(fd, fh.size) == -1))
        LOG(LL_ERROR, LCF_FILEIO, "Could not restore the size of memfd %s (fd=%d): %s", fh.fileName, fd, strerror(errno));

    if (fh.size == 0)
        return;

    /* Zero the whole file, so that only the other pages have to be written */
    bool zeroed = (fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, fh.size) == 0);
    const off_t page_size = Utils::getPageSize();

    for (off_t page = 0; page < fh.size; page += page_size) {
        off_t end = std::min(page + page_size, fh.size);

        if (zeroed && std::all_of(fh.memfdContents + page, fh.memfdContents + end, [](char c) { return c == 0; }))
            continue;

        for (off_t pos = page; pos < end;) {
            ssize_t ret = pwrite(fd, fh.memfdContents + pos, end - pos, pos);
            if ((ret == -1) && (errno == EINTR))
                continue;
            if (ret <= 0) {
                LOG(LL_ERROR, LCF_FILEIO, "Could not restore the contents of memfd %s (fd=%d)", fh.fileName, fd);
                return;
            }
            pos += ret;
        }
    }
    LOG(LL_DEBUG, LCF_FILEIO, "Restore %jd bytes of memfd %s (fd=%d)", static_cast<intmax_t>(fh.size), fh.fileName, fd);
}
#endif

void recoverMemfdContents(bool restore)
{
    for (FileHandle &fh : getFileList()) {
        if (!fh.memfdContents)
            continue;
#ifdef __linux__
        if (restore)
            restoreMemfdContents(fh);
#endif
        std::free(fh.memfdContents);
        fh.memfdContents = nullptr;
    }
}

void trackAllFiles()
{
    updateAllFiles();

    auto& filehandles = getFileList();
    
    for (FileHandle &fh : filehandles) {
        trackFile(fh);
#ifdef __linux__
        if ((fh.type == FileHandle::FILE_MEMFD) && fh.needsTracking())
            saveMemfdContents(fh);
#endif
    }
}

void trackFile(FileHandle &fh)
{

    /* Save the file offset */
    if (fh.type == FileHandle::FILE_PIPE) {
        /* By now all the threads are suspended, so we don't have to worry about
         * racing to empty the pipe and possibly blocking.
         */
        LOG(LL_DEBUG, LCF_FILEIO, "Save pipe content (fd=%d,%d)", fh.fds[0], fh.fds[1]);

        if (fh.fds[0] < 0 || fh.fds[1] < 0) {
            /* This is common, when the other end belongs to another process */
            LOG(LL_DEBUG, LCF_FILEIO, "Skip saving incomplete pipe (fd=%d,%d)", fh.fds[0], fh.fds[1]);
            fh.size = -1;
            return;
        }

        int pipeSize;
        MYASSERT(ioctl(fh.fds[0], FIONREAD, &pipeSize) == 0);
        LOG(LL_DEBUG, LCF_FILEIO, "Save pipe size: %d", pipeSize);
        fh.size = pipeSize;
        if (fh.size > 0) {
            std::free(fh.pipeContents);
            fh.pipeContents = static_cast<char *>(std::malloc(fh.size));
            ssize_t bytes_read = Utils::readAll(fh.fds[0], fh.pipeContents, fh.size);
            if (bytes_read < 0) {
                LOG(LL_ERROR, LCF_FILEIO, "Could not save pipe content from pipe (fd=%d,%d)", fh.fds[0], fh.fds[1]);
                std::free(fh.pipeContents);
                fh.pipeContents = nullptr;
                fh.size = -1;
            }
            else if (bytes_read != fh.size) {
                LOG(LL_WARN, LCF_FILEIO, "Saved only %zd/%jd bytes from pipe (fd=%d,%d)", bytes_read, fh.size, fh.fds[0], fh.fds[1]);
                fh.size = bytes_read;
            }
        }
    }
    else if (fh.needsTracking()) {
        LOG(LL_DEBUG, LCF_FILEIO, "Track file %s (fd=%d)", fh.fileName, fh.fds[0]);

        if (fdatasync(fh.fds[0]) != 0) {
            LOG(LL_INFO, LCF_FILEIO, "Could not synchronize file %s (fd=%d) before tracking", fh.fileName, fh.fds[0]);
        }

        off_t currentOffset = lseek(fh.fds[0], 0, SEEK_CUR);
        if (currentOffset == -1) {
            LOG(LL_ERROR, LCF_FILEIO, "Could not get current offset for file %s (fd=%d)", fh.fileName, fh.fds[0]);
            fh.fileOffset = -1;
            fh.size = -1;
            return;
        }

        fh.fileOffset = currentOffset;
        fh.size = lseek(fh.fds[0], 0, SEEK_END);

        if (fh.size == -1) {
            LOG(LL_DEBUG, LCF_FILEIO, "Could not get size for file %s (fd=%d)", fh.fileName, fh.fds[0]);
            return;
        }
        
        if (lseek(fh.fds[0], fh.fileOffset, SEEK_SET) == -1) {
            LOG(LL_ERROR, LCF_FILEIO, "Could not restore offset for file %s (fd=%d)", fh.fileName, fh.fds[0]);
            fh.fileOffset = -1;
        }

        LOG(LL_DEBUG, LCF_FILEIO, "Save file offset %jd and size %jd", fh.fileOffset, fh.size);
    }
}

void recoverFileOffsets()
{
    for (FileHandle &fh : getFileList()) {

        if (!fh.needsTracking())
            continue;

        /* Only seek if we have a valid offset */
        if (fh.fileOffset == -1) {
            continue;
        }

        off_t current_size = -1;
        if (fh.size != -1) {
            current_size = lseek(fh.fds[0], 0, SEEK_END);

            if (current_size == -1) {
                LOG(LL_ERROR, LCF_FILEIO, "Error getting size of file %s (fd=%d)", fh.fileName, fh.fds[0]);
            }
        }

        ssize_t ret = lseek(fh.fds[0], fh.fileOffset, SEEK_SET);

        if (current_size != -1 && current_size != fh.size) {
            LOG(LL_WARN, LCF_FILEIO, "File %s (fd=%d) changed size from %jd to %jd", fh.fileName, fh.fds[0], fh.size, current_size);
        }

        if (ret == -1) {
            LOG(LL_ERROR, LCF_FILEIO, "Error seeking %jd bytes into file %s (fd=%d)", fh.fileOffset, fh.fileName, fh.fds[0]);
        }
        else {
            LOG(LL_DEBUG, LCF_FILEIO, "Restore file offset %s (fd=%d) to %jd", fh.fileName, fh.fds[0], fh.fileOffset);
        }

        fh.fileOffset = -1;
    }
}

void recoverPipeContents()
{
    for (FileHandle &fh : getFileList()) {
        if (!(fh.type == FileHandle::FILE_PIPE))
            continue;

        /* Only recover if we have valid contents */
        if (!fh.pipeContents || fh.size < 0) {
            continue;
        }

        if (fh.fds[0] < 0 || fh.fds[1] < 0) {
            LOG(LL_DEBUG, LCF_FILEIO, "Skip restoring incomplete pipe (fd=%d,%d)", fh.fds[0], fh.fds[1]);
            std::free(fh.pipeContents);
            fh.pipeContents = nullptr;
            fh.size = -1;
            continue;
        }

        /* Empty the pipe */
        int pipesize;
        MYASSERT(ioctl(fh.fds[0], FIONREAD, &pipesize) == 0);
        if (pipesize != 0) {
            char* tmp = static_cast<char *>(std::malloc(pipesize));
            ssize_t drained = Utils::readAll(fh.fds[0], tmp, pipesize);
            if (drained != pipesize) {
                LOG(LL_ERROR, LCF_FILEIO, "Could not fully drain pipe before restore (fd=%d,%d): %zd/%d bytes", fh.fds[0], fh.fds[1], drained, pipesize);
                std::free(tmp);
                std::free(fh.pipeContents);
                fh.pipeContents = nullptr;
                fh.size = -1;
                continue;
            }
            std::free(tmp);
        }

        ssize_t ret = Utils::writeAll(fh.fds[1], fh.pipeContents, fh.size);

        if (ret != fh.size) {
            LOG(LL_ERROR, LCF_FILEIO, "Error recovering %jd bytes into pipe (fd=%d,%d): restored %zd bytes", fh.size, fh.fds[0], fh.fds[1], ret);
        }
        else {
            LOG(LL_DEBUG, LCF_FILEIO, "Restore pipe (fd=%d,%d) size to %jd", fh.fds[0], fh.fds[1], fh.size);
        }

        std::free(fh.pipeContents);
        fh.pipeContents = nullptr;
        fh.size = -1;
    }
}

void syncFileDescriptors()
{
    /* Browse all possible values of fd. We don't go past our reserve value,
     * which contains the fds for the state loading procedure */ 
    for (int fd = 3; fd < FileDescriptorManip::reserveState(); fd++) {
        /* Query for a registered file handle (excluding pipes) */
        const FileHandle& fh = FileHandleList::fileHandleFromFd(fd);
        bool fdRegistered = (fh.fds[0] == fd) || (fh.fds[1] == fd);

        /* Look at existing file descriptor and get symlink */
        char fd_str[26] = {};
        snprintf(fd_str, sizeof(fd_str), "/proc/self/fd/%d", fd);

        char buf[1024] = {};
        ssize_t buf_size = readlink(fd_str, buf, 1024);
        bool fdOpened = false;

        if (buf_size != -1) {
            if (buf_size == 1024) {
                /* Truncation occured */
                buf[1023] = '\0';
                LOG(LL_WARN, LCF_CHECKPOINT | LCF_FILEIO, "Symlink of file fd %d was truncated: %s", fd, buf);
            }

            fdOpened = true;
        }

        /* Handle all cases of fd */
        if (!fdRegistered && !fdOpened) {
            continue;
        }
        if (fdRegistered && fdOpened) {
            /* Check for matching path */
            if (0 != strcmp(fh.fileName, buf)) {
                LOG(LL_DEBUG, LCF_CHECKPOINT | LCF_FILEIO, "File descriptor %d is currently linked to %s, but was linked to %s in savestate", fd, buf, fh.fileName);
                close(fd);
                fdOpened = false;
            }
        }
        if (!fdRegistered && fdOpened) {
            /* The file descriptor must be closed, because it is not present in
             * the savestate */
            LOG(LL_DEBUG, LCF_CHECKPOINT | LCF_FILEIO, "File %s with fd %d should not be present after loading the state, so it is closed", buf, fd);
            close(fd);
        }
        if (fdRegistered && !fdOpened) {
            /* The file descriptor must be opened, because it is present in
             * the savestate */
            LOG(LL_DEBUG, LCF_CHECKPOINT | LCF_FILEIO, "File %s with fd %d should be opened", fh.fileName, fd);

            /* We must open the file with the same fd as the one saved in the state */
            int next_fd = FileDescriptorManip::enforceNext(fd);
            
            if (next_fd == -1) {
                LOG(LL_WARN, LCF_CHECKPOINT | LCF_FILEIO, "Could not recreate fd %d because fd manipulation failed", fd);
                continue;
            }

            if (next_fd > fd) {
                LOG(LL_WARN, LCF_CHECKPOINT | LCF_FILEIO, "Could not recreate fd %d because we went past it after calling dup(), which returned %d", fd, next_fd);
                continue;
            }

            if (next_fd != fd) {
                LOG(LL_WARN, LCF_CHECKPOINT | LCF_FILEIO, "Could not recreate fd %d because it is already opened", fd);
                continue;
            }

            /* Recreate a memfd if savefile */
            const SaveFile* sf = SaveFileList::getSaveFile(fd);
            if (sf) {
                int new_fd = syscall(SYS_memfd_create, sf->filename.c_str(), 0);
                if (new_fd < 0) {
                    LOG(LL_ERROR, LCF_CHECKPOINT | LCF_FILEIO, "Could not create memfd");
                    continue;                    
                }
                if (new_fd != fd) {
                    LOG(LL_WARN, LCF_CHECKPOINT | LCF_FILEIO, "Recreate fd was supposed to be %d but is instead %d...", fd, new_fd);
                    close(new_fd);
                    continue;
                }
            }
            else if (fh.type == FileHandle::FILE_REGULAR) {
                /* TODO: We assume that the non-savefile file is read-only for now */
                int new_fd = open(fh.fileName, O_RDONLY);
                if (new_fd < 0) {
                    LOG(LL_ERROR, LCF_CHECKPOINT | LCF_FILEIO, "Could not open file %s", fh.fileName);
                    continue;                    
                }
                if (new_fd != fd) {
                    LOG(LL_WARN, LCF_CHECKPOINT | LCF_FILEIO, "Recreate fd was supposed to be %d but is instead %d...", fd, new_fd);
                    close(new_fd);
                    continue;
                }
            }
            else if (fh.type == FileHandle::FILE_PIPE) {
                /* TODO: enforce that the second fd is also correct! Also put the correct flag. */
                int fds[2] = {-1, -1};
                if (pipe2(fds, O_NONBLOCK) != 0) {
                    LOG(LL_ERROR, LCF_CHECKPOINT | LCF_FILEIO, "Could not recreate pipe");
                    continue;                    
                }
                if (fds[0] != fh.fds[0] || fds[1] != fh.fds[1]) {
                    LOG(LL_WARN, LCF_CHECKPOINT | LCF_FILEIO, "Recreate pipe fd was supposed to be (%d, %d) but is instead (%d, %d)...", fh.fds[0], fh.fds[1], fds[0], fds[1]);
                    close(fds[0]);
                    close(fds[1]);
                    continue;
                }
                if (fds[1] == (fds[0] + 1)) {
                    /* The two fds are consecutive, we skip processing the next fd value */
                    fd++;
                }
            }
            else {
                LOG(LL_ERROR, LCF_CHECKPOINT | LCF_FILEIO, "Non-standard file %s is supposed to be opened after state loaded", fh.fileName);
            }
        }
    }

    FileDescriptorManip::closeAll();
}

}

}
