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

    // True while this thread is inside the table. An insert allocates, and on the console the
    // first allocation of the process starts the heap, which opens /app0/dev-settings.txt through
    // the wrapped open(): that open comes back here on the same thread with the lock held (#47).
    // The nested call is skipped instead of locking twice: the table is a diagnostic, and a
    // missing entry costs one line of EDEN_FD_PATHS.
    inline thread_local bool t_inside = false;

    class Inside
    {
    public:
        Inside() noexcept : entered_{!t_inside} { t_inside = true; }
        ~Inside()
        {
            if (entered_)
                t_inside = false;
        }
        Inside(const Inside &) = delete;
        Inside &operator=(const Inside &) = delete;
        [[nodiscard]] bool Entered() const noexcept { return entered_; }

    private:
        bool entered_;
    };

    inline void Remember(int fd, const char *path)
    {
        if (fd < 0 || path == nullptr)
            return;
        const Inside inside;
        if (!inside.Entered())
            return;
        std::lock_guard lock{g_mutex};
        Table()[fd] = path;
    }

    inline void Forget(int fd)
    {
        const Inside inside;
        if (!inside.Entered())
            return;
        std::lock_guard lock{g_mutex};
        Table().erase(fd);
    }

    // Runs `read` on the table under the lock. A call from inside the table reads nothing.
    template <class Read>
    void Visit(Read &&read)
    {
        const Inside inside;
        if (!inside.Entered())
            return;
        std::lock_guard lock{g_mutex};
        read(Table());
    }
}
