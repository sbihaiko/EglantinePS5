// RED evidence for finding 2: WaitData reads Job::first/count while the caller fills them in
// state 5. Built with -fsanitize=thread; not part of the repository's check build.
#include "swap_writer.h"
#include <cstdio>
#include <thread>

static bool Write(void*, const void*, std::size_t, std::uint64_t, bool) { return true; }

int main() {
    EdenSwapWriter::Writer writer(1, Write, nullptr, nullptr, nullptr);
    EdenSwapWriter::Job* job = writer.Claim();
    if (job == nullptr) return 2;
    std::thread reader{[&] {
        for (int i = 0; i < 200000; ++i) (void)writer.WaitData(0, 0);
    }};
    for (int round = 0; round < 200000; ++round) {   // the caller fills the claimed job, as SwapAppend does
        job->first = static_cast<std::uint32_t>(round);
        job->count = 1;
    }
    reader.join();
    job->first = 0;
    job->count = 1;
    writer.Publish(job);
    writer.Drain();
    std::printf("tsan-waitdata done\n");
    return 0;
}
