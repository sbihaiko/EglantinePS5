// Host check of the descriptor table (headless/nfs/fd_paths.h), #47.
//
// On the console the table's first insert was the first allocation of the process. That
// allocation starts the heap, and the heap opens /app0/dev-settings.txt through the wrapped
// open(), which records the descriptor in the same table on the same thread while the first
// insert holds the lock. The second lock threw inside a noexcept function and the app aborted.
// Here a replaced operator new plays the heap: its first allocation records a descriptor.
#include "../headless/nfs/fd_paths.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <unistd.h>

namespace
{
    bool g_armed = false;

    void Hung(int)
    {
        static const char line[] = "FAIL: the table locked itself (a nested record hung)\n";
        (void)!write(2, line, sizeof(line) - 1);
        _exit(1);
    }
}

void *operator new(std::size_t size)
{
    if (g_armed)
    {
        g_armed = false;
        EdenFdPaths::Remember(99, "/app0/dev-settings.txt"); // the heap's own open()
    }
    if (void *p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc{};
}

void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }

int main()
{
    std::signal(SIGALRM, Hung);
    alarm(10);
    g_armed = true;
    EdenFdPaths::Remember(3, "/data/eglantineps5/env.txt");
    alarm(0);

    std::size_t count = 0;
    bool outer = false;
    EdenFdPaths::Visit([&](const auto &table) {
        count = table.size();
        outer = table.count(3) == 1;
    });
    if (!outer)
    {
        std::fprintf(stderr, "FAIL: the outer descriptor was not recorded (table holds %zu)\n", count);
        return 1;
    }
    EdenFdPaths::Forget(3);
    EdenFdPaths::Forget(99);
    std::printf("fd path re-entry: ok (%zu recorded)\n", count);
    return 0;
}
