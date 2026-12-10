#include "common/eden_cpu_frame.h"
#include <cassert>
#include <cstring>

using Eden::CpuFrame::Append;

int main() {
    // A field that fits is appended and reported as whole.
    char line[16];
    std::size_t used = 0;
    assert(Append(line, sizeof(line), used, "abc"));
    assert(used == 3 && std::strcmp(line, "abc") == 0);
    // A field that does not fit is reported, and `used` stays inside the buffer (was: past it).
    char small[8];
    std::size_t cut = 0;
    assert(!Append(small, sizeof(small), cut, "abcdefgh"));
    assert(cut == sizeof(small) - 1 && std::strlen(small) == 7);
    // Nothing more goes in after the cut.
    assert(!Append(small, sizeof(small), cut, "x"));
    assert(cut == sizeof(small) - 1);
    return 0;
}
