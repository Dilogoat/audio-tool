// Keeps large audio buffers on disk instead of in RAM (Linux/macOS CLI only).
//
// Every stage of the engine reads and writes whole-recording sample buffers,
// mostly front to back. An hour of stereo is 1.3 GB per copy and a stage needs
// two, which does not fit a small server. With AUDIO_TOOL_SCRATCH_DIR set,
// allocations of at least kThreshold are backed by an unlinked temporary file
// in that folder: the kernel keeps the pages in use cached and writes the rest
// out, so resident memory follows what is available rather than the length of
// the recording, and the processing code needs no changes.
//
// This replaces the global operator new/delete, which the standard allows.
// Without the variable everything goes to malloc as usual. With it, a buffer the
// folder has no room for throws std::bad_alloc (one failed file, clean message)
// instead of falling back to RAM the machine does not have.

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

constexpr std::size_t kThreshold = std::size_t{8} << 20;
constexpr std::size_t kMaxMaps = 512;

struct Mapping {
    void* address = nullptr;
    std::size_t size = 0;
};

// Constant-initialised: operator new runs before any dynamic initialiser.
std::mutex g_mutex;
Mapping g_maps[kMaxMaps];
std::size_t g_total = 0;  // bytes currently mapped

// nullptr: not spilling, use malloc. Throws when the folder cannot hold it.
void* map_file(std::size_t size) {
    const char* dir = std::getenv("AUDIO_TOOL_SCRATCH_DIR");
    if (dir == nullptr || *dir == '\0') {
        return nullptr;
    }
    const std::lock_guard<std::mutex> lock(g_mutex);
    Mapping* slot = nullptr;
    for (auto& m : g_maps) {
        if (m.address == nullptr) {
            slot = &m;
            break;
        }
    }
    if (slot == nullptr) {
        return nullptr;
    }
    // AUDIO_TOOL_SCRATCH_MAX_MB caps the total, so one job cannot fill a disk
    // that other programs share.
    const char* limit = std::getenv("AUDIO_TOOL_SCRATCH_MAX_MB");
    if (limit != nullptr && *limit != '\0' &&
        g_total + size > static_cast<std::size_t>(std::strtoull(limit, nullptr, 10)) << 20) {
        throw std::bad_alloc();
    }
    char path[4096];
    const int len = std::snprintf(path, sizeof(path), "%s/audiotool-XXXXXX", dir);
    if (len < 0 || static_cast<std::size_t>(len) >= sizeof(path)) {
        throw std::bad_alloc();
    }
    const int fd = mkstemp(path);
    if (fd < 0) {
        throw std::bad_alloc();
    }
    unlink(path);  // gone with the last mapping, even after a crash
    void* p = MAP_FAILED;
#ifdef __linux__
    // Reserve the blocks now: running out of disk later would be a SIGBUS.
    const bool sized = posix_fallocate(fd, 0, static_cast<off_t>(size)) == 0;
#else
    const bool sized = ftruncate(fd, static_cast<off_t>(size)) == 0;
#endif
    if (sized) {
        p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    }
    close(fd);
    if (p == MAP_FAILED) {
        throw std::bad_alloc();
    }
    *slot = {p, size};
    g_total += size;
    return p;
}

bool unmap_file(void* p) noexcept {
    // Mappings are page aligned; almost no malloc result is, so this skips the
    // lock for ordinary frees.
    if ((reinterpret_cast<std::uintptr_t>(p) & 0xFFF) != 0) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(g_mutex);
    for (auto& m : g_maps) {
        if (m.address == p) {
            munmap(p, m.size);
            g_total -= m.size;
            m = {};
            return true;
        }
    }
    return false;
}

}  // namespace

void* operator new(std::size_t size) {
    if (size >= kThreshold) {
        if (void* p = map_file(size)) {
            return p;
        }
    }
    for (;;) {
        if (void* p = std::malloc(size == 0 ? 1 : size)) {
            return p;
        }
        const auto handler = std::get_new_handler();
        if (handler == nullptr) {
            throw std::bad_alloc();
        }
        handler();
    }
}

void operator delete(void* p) noexcept {
    if (p != nullptr && !unmap_file(p)) {
        std::free(p);
    }
}

void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
