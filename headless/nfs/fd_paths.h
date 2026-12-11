#pragma once

// Which paths hold the process's descriptors (EDEN_FD_PATHS in stderr.log, every 20 s): the
// console allows ~267, far fewer than RLIMIT_NOFILE says. The wrapped open() and fopen() of
// headless/nfs/nfs.cpp record each descriptor here; tools/check-fd-path-reentry.cpp checks it
// on the host.

#include <mutex>
#include <string>
#include <unordered_map>

namespace EdenFdPaths
{
    inline std::mutex g_mutex;

    inline std::unordered_map<int, std::string> &Table()
    {
        static std::unordered_map<int, std::string> paths;
        return paths;
    }

    inline void Remember(int fd, const char *path)
    {
        if (fd < 0 || path == nullptr)
            return;
        std::lock_guard lock{g_mutex};
        Table()[fd] = path;
    }

    inline void Forget(int fd)
    {
        std::lock_guard lock{g_mutex};
        Table().erase(fd);
    }

    // Runs `read` on the table under the lock.
    template <class Read>
    void Visit(Read &&read)
    {
        std::lock_guard lock{g_mutex};
        read(Table());
    }
}
