#pragma once
// (longshot) Shaders the player left out from the Debug tab's GPU freeze shader row (gpu/vk/vk_menu.cpp): their programs'
// draws and dispatches are not recorded (vk_draw.cpp draw, dispatch), so a game whose GPU stops on one goes on past the place
// it stopped, without what that program draws or computes there. Saved in longshot_options.ini as gpu_skip=<key>,<key>.
//
// The suspect is the program the PS5's watchdog named when the GPU last stopped presenting for 2 s (host/ps5/win32_ps5.c
// memory_floor_watch: the last GPU_FREEZE_2S line in logs/crash_trace.txt, its prog_key and is_compute).
//
// The list is read on every draw and dispatch and changed from the menu: a fixed array of atomics, no lock to read.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace gpu_skip {

constexpr int kMax = 32;
inline std::atomic<uint64_t> keys[kMax];
inline std::atomic<int> count{0};
inline std::mutex edit_mu;

/// The builder's list (ps5/builder/known_gpu_hangs.txt, written into longshot_env.txt as RX_VK_GPU_SKIP=<key>,...): the
/// shaders known to hang the GPU, left out from the start of every run. Read once, never changed after; not written to the
/// ini, so the line taken out of longshot_env.txt draws them again. keys_in parses the same text as from_text
inline std::vector<uint64_t> keys_in(const char* text) {
    std::vector<uint64_t> out;
    for (const char* q = text; q && *q;) {
        while (*q == ',' || *q == ' ' || *q == '\t') q++;
        const char* e = q;
        while ((*e >= '0' && *e <= '9') || (*e >= 'a' && *e <= 'f') || (*e >= 'A' && *e <= 'F')) e++;
        if (e - q == 16) {
            const uint64_t k = strtoull(std::string(q, 16).c_str(), nullptr, 16);
            bool seen = !k;
            for (const uint64_t o : out) seen |= o == k;
            if (!seen) out.push_back(k);
        }
        while (*e && *e != ',' && *e != ' ' && *e != '\t') e++;   // (the rest of a malformed key)
        q = e;
    }
    return out;
}
inline const std::vector<uint64_t>& from_build() {
    static const std::vector<uint64_t> list = keys_in(getenv("RX_VK_GPU_SKIP"));
    return list;
}
/// (the Skipped shaders row's Enter: the builder's list drawn again too, for this run)
inline std::atomic<bool> build_off{false};
/// All 64 bits, and nothing else: only the program a freeze named is left out. (Crash traces before bit 63 was kept wrote
/// keys without it; such a key is not widened to the program with bit 63 set, which may be one every frame needs: a PS5
/// whose lists named three such keys went black, the game running under it)
inline bool key_matches(uint64_t listed, uint64_t live) { return listed == live; }
inline bool from_build_has(uint64_t key) {
    if (build_off.load(std::memory_order_relaxed)) return false;
    for (const uint64_t k : from_build())
        if (key_matches(k, key)) return true;
    return false;
}

/// (the player's list only: the one add, clear and the ini work on)
inline bool mine_has(uint64_t key) {
    const int n = count.load(std::memory_order_acquire);
    for (int i = 0; i < n; i++)
        if (key_matches(keys[i].load(std::memory_order_relaxed), key)) return true;
    return false;
}

inline bool contains(uint64_t key) { return mine_has(key) || from_build_has(key); }

/// false when the player's list has it already, or is full
inline bool add(uint64_t key) {
    std::lock_guard lk(edit_mu);
    if (!key || mine_has(key)) return false;
    const int n = count.load(std::memory_order_relaxed);
    if (n >= kMax) return false;
    keys[n].store(key, std::memory_order_relaxed);
    count.store(n + 1, std::memory_order_release);
    return true;
}

/// (the GPU freeze shader row On, vk_menu.cpp) the program a freeze stopped on, left out from now on: false when it is
/// none, left out already (the player's or the builder's) or the list is full. A shader that stops the GPU throws nothing
/// the CPU can catch, and the GPU cannot end one shader: the catch is where the stop is seen (the PS5 watchdog's freeze,
/// rx_vk_gpu_freeze_caught; a lost device or the hang watch ending the game, rx_vk_gpu_lost_caught) and the next start's
/// last freeze. Its translation failing is caught apart (vk_shader.cpp: the program failed, its draws left out)
inline bool skip_freeze(uint64_t key) { return key && !contains(key) && add(key); }

/// The frame (present count) each program was first drawn or dispatched at this run, by key (vk_draw.cpp draw, dispatch: once a
/// variant). A freeze leaves out only a program new to the run: one drawn for long before without stopping the GPU is more
/// likely one much of the picture needs (the last program drawn when the GPU stopped, not the one that stopped it). On a PS5,
/// Kokiri Forest: graphics b7914ae65792d0c8, drawn every frame for 21 min, was the last drawn at a freeze; left out, the
/// screen went black at every start after. A fixed table of atomics, written once a key, no lock
constexpr int kSeen = 8192;
inline std::atomic<uint64_t> seen_key[kSeen];
inline std::atomic<int64_t> seen_at[kSeen];   // (the frame + 1; 0: not written yet)
/// The frames a program stays new for after its first draw (about 10 to 20 s)
constexpr int64_t kNewFrames = 600;
inline void note_drawn(uint64_t key, int64_t frame) {
    if (!key) return;
    for (uint32_t i = (uint32_t)(key ^ (key >> 31)) & (kSeen - 1), n = 0; n < 64; n++, i = (i + 1) & (kSeen - 1)) {
        uint64_t k = seen_key[i].load(std::memory_order_acquire);
        if (!k && seen_key[i].compare_exchange_strong(k, key, std::memory_order_acq_rel)) {
            seen_at[i].store(frame + 1, std::memory_order_release);
            return;
        }
        if (k == key) return;   // (the first draw's frame stays)
    }
}
/// The frame the program was first drawn at, -1 when not known (not noted yet, or the table full)
inline int64_t drawn_since(uint64_t key) {
    if (!key) return -1;
    for (uint32_t i = (uint32_t)(key ^ (key >> 31)) & (kSeen - 1), n = 0; n < 64; n++, i = (i + 1) & (kSeen - 1)) {
        const uint64_t k = seen_key[i].load(std::memory_order_acquire);
        if (!k) return -1;
        if (k == key) return seen_at[i].load(std::memory_order_acquire) - 1;
    }
    return -1;
}
/// A freeze at frame now may leave the program out: first drawn at most kNewFrames before. Not known: no (a black screen is
/// worse than a freeze the player can see)
inline bool new_to_run(uint64_t key, int64_t now) {
    const int64_t since = drawn_since(key);
    return since >= 0 && now - since <= kNewFrames;
}

/// The player's own list emptied (a draw already reading the old count may still leave one out: harmless)
inline void clear() {
    std::lock_guard lk(edit_mu);
    count.store(0, std::memory_order_release);
}

/// (the Skipped shaders row's Enter) every program drawn again: the player's list emptied and saved so, the builder's
/// left aside until the next start
inline void restore_all() {
    clear();
    build_off.store(true, std::memory_order_relaxed);
}

/// How many are left out now: the player's and the builder's
inline int total() {
    int n = count.load(std::memory_order_acquire);
    if (!build_off.load(std::memory_order_relaxed))
        for (const uint64_t k : from_build()) {
            bool mine = false;
            for (int i = 0, m = count.load(std::memory_order_acquire); i < m; i++)
                mine |= keys[i].load(std::memory_order_relaxed) == k;
            n += !mine;
        }
    return n;
}

inline std::vector<uint64_t> list() {
    std::vector<uint64_t> out;
    const int n = count.load(std::memory_order_acquire);
    for (int i = 0; i < n; i++) out.push_back(keys[i].load(std::memory_order_relaxed));
    return out;
}

/// "53fcaee4dc45c6ee,0123456789abcdef": the ini's gpu_skip= value
inline std::string to_text() {
    std::string out;
    char hex[20];
    for (const uint64_t k : list()) {
        snprintf(hex, sizeof hex, "%016llx", (unsigned long long)k);
        if (!out.empty()) out += ',';
        out += hex;
    }
    return out;
}

/// the ini's value: keys of 16 hex digits, separated by commas or spaces; anything else is passed over
inline void from_text(const char* text) {
    clear();
    for (const uint64_t k : keys_in(text)) add(k);
}

/// (the Skipped shaders row's line) every key left out now, the builder's marked so: "53fcaee4dc45c6ee (build), ..."
inline std::string describe() {
    std::string out;
    char hex[20];
    const std::vector<uint64_t> mine = list();
    const auto put = [&](uint64_t k, const char* tag) {
        snprintf(hex, sizeof hex, "%016llx", (unsigned long long)k);
        if (!out.empty()) out += ", ";
        out += hex;
        out += tag;
    };
    for (const uint64_t k : mine) put(k, "");
    if (!build_off.load(std::memory_order_relaxed))
        for (const uint64_t k : from_build()) {
            bool listed = false;
            for (const uint64_t m : mine) listed |= m == k;
            if (!listed) put(k, " (build)");
        }
    return out;
}

/// The program the GPU was running when it last stopped presenting, in a run before this one
struct Freeze {
    bool found = false;
    uint64_t key = 0;
    bool compute = false;
    long long present = 0;   // (the frame it stopped at)
};

/// From crash_trace.txt's text: its last GPU_FREEZE_2S line, whatever came after it (the restarts of the runs after a freeze
/// that ended one: BOOT_WATCHDOG_ACTIVE lines, the first start's restarts among them)
inline Freeze last_freeze(const std::string& trace) {
    std::vector<std::string> lines;
    for (size_t at = 0; at < trace.size();) {
        const size_t end = trace.find('\n', at);
        lines.push_back(trace.substr(at, end == std::string::npos ? std::string::npos : end - at));
        at = end == std::string::npos ? trace.size() : end + 1;
    }
    Freeze f;
    for (size_t i = lines.size(); i-- > 0;) {
        const std::string& l = lines[i];
        if (l.find("GPU_FREEZE_2S") == std::string::npos) continue;
        const size_t k = l.find("prog_key="), c = l.find("is_compute="), p = l.find("present=");
        if (k == std::string::npos || l.size() < k + 9 + 16) continue;
        f.key = strtoull(l.substr(k + 9, 16).c_str(), nullptr, 16);
        f.compute = c != std::string::npos && l.size() > c + 11 && l[c + 11] == '1';
        f.present = p != std::string::npos ? atoll(l.c_str() + p + 8) : 0;
        f.found = f.key != 0;
        break;
    }
    return f;
}

}   // namespace gpu_skip
