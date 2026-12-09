#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the JIT's re-entry cache (EDEN_JIT_REENTRY_CACHE) against the group it stands in for.

A hit of the cache hands Run a code pointer without the group's lock and its find
(Eglantine/src/dynarmic/src/dynarmic/backend/x64/a64_interface.cpp, EdenReentryLookup). It is
right only while JitGroup::forget_epoch (jit_group.h) advances before any block leaves the group.
A stale pointer runs wrong guest code with no sign, so this check holds the sources to that:

  1. Sources. `blocks` is private to JitGroup and no friend reaches it. Only Register adds to it
     and only Invalidate, InvalidateLocation and Clear take from it; each of the three advances
     forget_epoch before its first erase or clear. Nothing else writes forget_epoch. The lookup
     reads the epoch before the group lookup that fills an entry. Run asks its return stack first,
     and calls the cache inside EdenEnter, whose test for a clear still follows the lookup.
  2. Model. JitGroup and EdenReentryLookup, as written, are compiled with the host compiler
     against stubs. Three cores with caches of 1, 4 and 64 entries look up, invalidate and clear
     at random: every pointer a lookup returns is the one the group holds at that moment.
  3. Control. The same model with the three advances taken out must fail: it shows that the
     model sees a stale pointer.

Usage: python3 tools/check-jit-reentry-cache.py
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
X64 = ROOT / 'Eglantine/src/dynarmic/src/dynarmic/backend/x64'
ADVANCE = 'forget_epoch.fetch_add(1, std::memory_order_seq_cst);'
group_source = (X64 / 'jit_group.h').read_text()
jit_source = (X64 / 'a64_interface.cpp').read_text()


def body(text, head):
    """The member function or struct that starts with the line `head` (four spaces deep)."""
    found = re.search(r'^    ' + re.escape(head) + r'.*?^    \};?$', text, re.M | re.S)
    assert found, head
    return found.group()


# 1. Sources.
group_class = re.search(r'^class JitGroup \{.*?^\};$', group_source, re.M | re.S).group()
public, private = group_class.split('\nprivate:\n')
assert re.search(r'^    ::Common::unordered_map<IR::LocationDescriptor, Block> blocks;$', private, re.M)
assert 'blocks' not in re.sub(r'//[^\n]*', '', public.split('    JitGroupLock mutex;')[0])
assert 'friend' not in group_class
calls = set(re.findall(r'\bblocks\.(\w+)\(', group_class))
assert calls == {'find', 'end', 'try_emplace', 'erase', 'clear'}, calls
assert not re.search(r'\bblocks\s*(\[|=[^=])', group_class)
takers = {'Invalidate': 'std::vector<u64> Invalidate(', 'InvalidateLocation': 'std::vector<u64> InvalidateLocation(',
          'Clear': 'void Clear() {'}
taken = 0
for name, head in takers.items():
    text = body(group_class, head)
    first = min(at for at in (text.find('blocks.erase('), text.find('blocks.clear(')) if at >= 0)
    assert 0 <= text.find(ADVANCE) < first, name
    assert text.count(ADVANCE) == 1, name
    taken += text.count('blocks.erase(') + text.count('blocks.clear(')
assert taken == group_class.count('blocks.erase(') + group_class.count('blocks.clear('), 'a taker outside the three'
adder = body(group_class, 'bool Register(')
assert group_class.count('blocks.try_emplace(') == adder.count('blocks.try_emplace(') == 1
for path in sorted(X64.parent.parent.rglob('*')):
    if path.suffix in ('.h', '.cpp', '.inc') and path.name != 'jit_group.h':
        text = re.sub(r'//[^\n]*', '', path.read_text(errors='replace'))
        for use in re.findall(r'forget_epoch\W+\w*', text):
            assert re.fullmatch(r'forget_epoch\.load', use), (path.name, use)
assert re.sub(r'//[^\n]*', '', group_source).count('forget_epoch') == 4  # the member and the three advances

lookup = body(jit_source, 'CodePtr EdenReentryLookup() {')
entry = body(jit_source, 'struct EdenReentry {')
assert 0 < lookup.find('group->forget_epoch.load(std::memory_order_seq_cst)') < lookup.find('GetCurrentBlock()')
assert lookup.count('GetCurrentBlock()') == 1 and lookup.count('forget_epoch') == 1
assert 'entry.location == location && entry.epoch == epoch' in lookup
run = body(jit_source, 'HaltReason Run() {')
assert (0 < run.find('EdenEnter([this] {') < run.find('rsb_location_descriptors[new_rsb_ptr]')
        < run.find('if (eden_reentry_entries != 0)') < run.find('return EdenReentryLookup();')
        < run.find('GetCurrentBlock()') < run.find('block_of_code.RunCode('))
assert jit_source.count('EdenReentryLookup()') == 2  # its definition and Run: not Step, not the dispatcher
enter = body(jit_source, 'CodePtr EdenEnter(Lookup&& lookup) {')
assert (0 < enter.find('const u64 epoch = group->epoch.load(') < enter.find('lookup();')
        < enter.find('eden_state.store(EdenRunning') < enter.find('if (!group->clearing.load(')
        < enter.find('group->epoch.load(std::memory_order_seq_cst) == epoch') < enter.find('return code_ptr;'))
clear = body(jit_source, 'void EdenClearGroup() {')
assert 0 < clear.find('group->Clear();') < clear.find('group->epoch.fetch_add(1')

# 2 and 3. Model.
PROGRAM = r'''
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>
using u8 = std::uint8_t; using u32 = std::uint32_t; using u64 = std::uint64_t;
using std::uintptr_t;
namespace IR {
class LocationDescriptor {
public:
    explicit LocationDescriptor(u64 value) : value(value) {}
    bool operator==(const LocationDescriptor& o) const { return value == o.value; }
    u64 Value() const { return value; }
private:
    u64 value;
};
}
template<> struct std::hash<IR::LocationDescriptor> {
    std::size_t operator()(const IR::LocationDescriptor& x) const noexcept { return std::hash<u64>()(x.Value()); }
};
namespace Common { template<class K, class V> using unordered_map = std::unordered_map<K, V>; }
namespace boost::icl {
template<class T> struct discrete_interval {
    T first, last;
    static discrete_interval closed(T first, T last) { return {first, last}; }
};
template<class T> struct interval_set {
    std::vector<discrete_interval<T>> items;
    void add(discrete_interval<T> item) { items.push_back(item); }
};
}
template<class T> struct BlockRangeInformation {
    std::vector<std::pair<boost::icl::discrete_interval<T>, IR::LocationDescriptor>> held;
    void AddRange(boost::icl::discrete_interval<T> range, IR::LocationDescriptor location) { held.push_back({range, location}); }
    void ClearCache() { held.clear(); }
    std::vector<IR::LocationDescriptor> InvalidateRanges(const boost::icl::interval_set<T>& invalid) {
        std::vector<IR::LocationDescriptor> gone;
        for (std::size_t i = 0; i < held.size();) {
            bool hit = false;
            for (const auto& item : invalid.items)
                hit |= item.first <= held[i].first.last && held[i].first.first <= item.last;
            if (!hit) { ++i; continue; }
            gone.push_back(held[i].second);
            held.erase(held.begin() + static_cast<std::ptrdiff_t>(i));
        }
        return gone;
    }
};
struct JitGroupLock { void lock() noexcept {} bool try_lock() noexcept { return true; } void unlock() noexcept {} };
@GROUP@
using CodePtr = const void*;
static u64 serial;
struct Impl {
    struct { u64 pc = 0; u64 GetUniqueHash() const noexcept { return pc; } } jit_state;
    struct Counters { u64 block_lookups = 0; };
    struct { unsigned processor_id = 0; Counters* counters = nullptr; } conf;
    JitGroup* group = nullptr;
    u32 eden_reentry_entries = 0;
@ENTRY@
    std::vector<EdenReentry> eden_reentry;
    u64 eden_reentry_lookups = 0;
    u64 eden_reentry_hits = 0;
    u64 finds = 0;
    // The group lookup: a find, or a compilation that registers a block never seen before, at an
    // address that is not 16-aligned (Run rounds it up).
    CodePtr GetCurrentBlock() {
        ++finds;
        if (conf.counters) ++conf.counters->block_lookups;
        const IR::LocationDescriptor location{jit_state.GetUniqueHash()};
        if (const auto* block = group->Find(location)) return block->entrypoint;
        JitGroup::Block registered{};
        group->Register(location, {reinterpret_cast<const void*>(uintptr_t(0x100000 + 32 * ++serial + 1)), 16},
                        jit_state.pc, jit_state.pc + 3, {}, registered);
        return registered.entrypoint;
    }
@LOOKUP@
    Impl(JitGroup* group_, u32 entries, unsigned core) : group(group_), eden_reentry_entries(entries),
        eden_reentry(entries, EdenReentry{0, nullptr, 0}) { conf.processor_id = core; }
};
static CodePtr Aligned(const void* code) { return CodePtr((uintptr_t(code) + 15) & ~uintptr_t(15)); }
static u64 Pc(unsigned index) { return 0x8000000 + 4 * u64(index) + (index % 3 == 0 ? u64(1) << 40 : 0); }
int main(int argc, char**) {
    const bool control = argc > 1;  // built without the advances: only the random part, which must see it
    JitGroup group;
    // The epoch: only the three takers advance it, whether or not they find a block.
    if (!control) {
        JitGroup::Block out{};
        const u64 start = group.forget_epoch.load();
        assert(group.Register(IR::LocationDescriptor{8}, {&group, 4}, 8, 11, {}, out));
        assert(!group.Register(IR::LocationDescriptor{8}, {&out, 4}, 8, 11, {}, out) && out.entrypoint == &group);
        assert(group.Find(IR::LocationDescriptor{8}) && group.forget_epoch.load() == start);
        assert(group.InvalidateLocation(IR::LocationDescriptor{12}).empty() && group.forget_epoch.load() == start + 1);
        assert(group.Invalidate({}).empty() && group.forget_epoch.load() == start + 2);
        boost::icl::interval_set<u64> ranges;
        ranges.add(boost::icl::discrete_interval<u64>::closed(10, 10));
        assert(group.Invalidate(ranges).size() == 1 && group.forget_epoch.load() == start + 3);
        assert(!group.Find(IR::LocationDescriptor{8}));
        group.Clear();
        assert(group.forget_epoch.load() == start + 4);
    }
    // One entry: the last lookup only, and no hit after anything was forgotten.
    if (!control) {
        Impl::Counters counters;
        Impl core{&group, 1, 0};
        core.conf.counters = &counters;
        core.jit_state.pc = Pc(1);
        const CodePtr first = core.EdenReentryLookup();
        assert(core.finds == 1 && first == Aligned(group.Find(IR::LocationDescriptor{Pc(1)})->entrypoint));
        assert(uintptr_t(first) % 16 == 0 && first != group.Find(IR::LocationDescriptor{Pc(1)})->entrypoint);
        assert(core.EdenReentryLookup() == first && core.finds == 1 && core.eden_reentry_hits == 1);
        assert(counters.block_lookups == 2);  // a hit is still a lookup to the thread statistics
        assert(group.InvalidateLocation(IR::LocationDescriptor{Pc(2)}).empty());  // another location: no block went
        assert(core.EdenReentryLookup() == first && core.finds == 2);             // still no hit, same block
        assert(core.EdenReentryLookup() == first && core.finds == 2);
        assert(group.InvalidateLocation(IR::LocationDescriptor{Pc(1)}).size() == 1);
        const CodePtr second = core.EdenReentryLookup();
        assert(second != first && core.finds == 3);
        boost::icl::interval_set<u64> ranges;
        ranges.add(boost::icl::discrete_interval<u64>::closed(Pc(1) + 2, Pc(1) + 2));
        assert(group.Invalidate(ranges).size() == 1);
        const CodePtr third = core.EdenReentryLookup();
        assert(third != second && core.finds == 4);
        group.Clear();
        const CodePtr fourth = core.EdenReentryLookup();
        assert(fourth != third && core.finds == 5);
        core.jit_state.pc = Pc(2);
        (void)core.EdenReentryLookup();
        core.jit_state.pc = Pc(1);
        assert(core.EdenReentryLookup() == fourth && core.finds == 7);  // one entry: the other lookup took it
    }
    // Three cores of one group at random.
    Impl cores[3] = {{&group, 1, 0}, {&group, 4, 1}, {&group, 64, 2}};
    u64 seed = 0x9E3779B97F4A7C15ull, lookups = 0;
    const auto random = [&seed](unsigned below) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return unsigned((seed >> 33) % below);
    };
    for (unsigned step = 0; step < 400000; ++step) {
        const unsigned what = random(1000);
        const u64 pc = Pc(random(40));
        if (what < 970) {
            Impl& core = cores[random(3)];
            core.jit_state.pc = pc;
            const JitGroup::Block* const before = group.Find(IR::LocationDescriptor{pc});
            const CodePtr held = before ? before->entrypoint : nullptr;
            const u64 finds = core.finds;
            const CodePtr got = core.EdenReentryLookup();
            const JitGroup::Block* const now = group.Find(IR::LocationDescriptor{pc});
            ++lookups;
            if (!now || got != Aligned(now->entrypoint) || (held && now->entrypoint != held) ||
                (!held && core.finds == finds)) {
                std::printf("stale: step=%u core=%u pc=%llx\n", step, core.conf.processor_id, static_cast<unsigned long long>(pc));
                return 1;
            }
        } else if (what < 980) {
            (void)group.InvalidateLocation(IR::LocationDescriptor{pc});
        } else if (what < 995) {
            boost::icl::interval_set<u64> ranges;
            ranges.add(boost::icl::discrete_interval<u64>::closed(pc, pc + 4 * random(4)));
            (void)group.Invalidate(ranges);
        } else {
            group.Clear();
        }
    }
    u64 hits = 0;
    for (const Impl& core : cores) {
        assert(core.eden_reentry_hits > 0 && core.eden_reentry_hits < core.eden_reentry_lookups);
        assert(core.eden_reentry_lookups - core.eden_reentry_hits == core.finds);
        hits += core.eden_reentry_hits;
    }
    assert(cores[0].eden_reentry_hits < cores[2].eden_reentry_hits);
    std::printf("%llu %llu\n", static_cast<unsigned long long>(lookups), static_cast<unsigned long long>(hits));
    return 0;
}
'''


def build(directory, name, group_text):
    cpp = Path(directory) / (name + '.cpp')
    cpp.write_text(PROGRAM.replace('@GROUP@', group_text).replace('@ENTRY@', entry).replace('@LOOKUP@', lookup))
    binary = Path(directory) / name
    subprocess.run(['c++', '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(binary)], check=True)
    return binary


with tempfile.TemporaryDirectory(prefix='eden-jit-reentry-') as tmp:
    result = subprocess.run([str(build(tmp, 'check', group_class))], capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit('FAIL: the re-entry cache returned a pointer the group does not hold\n' + result.stdout + result.stderr)
    lookups, hits = result.stdout.split()
    assert group_class.count(ADVANCE) == 3
    control = subprocess.run([str(build(tmp, 'control', group_class.replace(ADVANCE, ''))), 'control'],
                             capture_output=True, text=True)
    if control.returncode != 1 or not control.stdout.startswith('stale: '):
        sys.exit('FAIL: the model does not see a stale pointer (the control without the advances did not report one)')
print(f'JIT re-entry cache PASS: {lookups} lookups, {hits} from the cache, none stale; '
      'the control without the epoch advances fails as it must')
