#include "herc_texture_archive.h"
#include "herc_telemetry.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
constexpr size_t kHeaderSize = 128;
constexpr char kMagic[8] = {'H', 'E', 'R', 'C', '3', 'P', 'K', '\0'};
constexpr uint32_t kVersion = 1;
constexpr size_t kEntrySize = 32;
constexpr uint64_t kMaxEntries = 1000000;
constexpr uint64_t kMaxPathTable = 256ull * 1024ull * 1024ull;
constexpr uint64_t kMaxPathLength = 65535;
constexpr uint64_t kPayloadAlignment = 4096;

uint32_t get32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}
uint64_t get64(const uint8_t* p) {
    return uint64_t(get32(p)) | (uint64_t(get32(p + 4)) << 32);
}
uint16_t get16(const uint8_t* p) {
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}

void set_error(char* dest, size_t capacity, const char* text) {
    if (dest && capacity) std::snprintf(dest, capacity, "%s", text);
}
void set_error(char* dest, size_t capacity, const std::string& text) {
    if (dest && capacity) std::snprintf(dest, capacity, "%s", text.c_str());
}

const std::array<uint32_t, 256>& crc_table() {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    return table;
}
uint32_t crc32_update(uint32_t crc, const void* data, size_t size) {
    const auto& table = crc_table();
    const auto* p = static_cast<const uint8_t*>(data);
    crc = ~crc;
    while (size--)
        crc = table[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}
uint32_t crc32_bytes(const void* data, size_t size) {
    return crc32_update(0, data, size);
}

bool safe_relative_path(std::string_view path) {
    if (path.empty() || path.size() > kMaxPathLength) return false;
    if (path.front() == '/' || path.back() == '/') return false;
    if (path.find('\\') != std::string_view::npos) return false;
    if (path.find('\0') != std::string_view::npos) return false;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        const size_t end = slash == std::string_view::npos ? path.size() : slash;
        const std::string_view component = path.substr(start, end - start);
        if (component.empty() || component == "." || component == "..") return false;
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

struct RawEntry {
    uint32_t path_offset = 0;
    uint32_t crc32 = 0;
    uint64_t data_offset = 0;
    uint64_t data_size = 0;
    uint16_t path_len = 0;
    uint16_t flags = 0;
    uint32_t reserved = 0;
};

struct ReadGuard {
    HercPackArchive* archive;
};

// File I/O helpers kept independent of std::filesystem streams so bounded
// payload reads are positional and can run concurrently.
bool read_exact_at(HercPackArchive* archive, uint64_t offset, void* dst, size_t n);
struct ArchiveOpenTelemetry {
    const char* path = nullptr;
    char* error = nullptr;
    uint64_t t0 = 0;
    uint64_t size = 0;
    uint64_t entries = 0;
    uint64_t payload_offset = 0;
    bool ok = false;
    ~ArchiveOpenTelemetry() {
        char local[512] = "";
        if (error) std::snprintf(local, sizeof local, "%s", error);
        herc_tel_event("archive_open",
                       "ok=%d path=%s size=%llu entries=%llu payload_off=%llu ms=%llu err=%s",
                       ok ? 1 : 0, path ? path : "",
                       (unsigned long long)size, (unsigned long long)entries,
                       (unsigned long long)payload_offset,
                       (unsigned long long)(herc_tel_now_ms() - t0),
                       local);
    }
};
std::atomic<uint64_t> g_tel_hi_ok{0}, g_tel_hi_fail{0}, g_tel_read_fail{0};
std::atomic<uint64_t> g_tel_entry_fail{0};
} // namespace

struct HercPackArchive {
    std::string path;
#ifdef _WIN32
    int fd = -1;
    mutable std::mutex io_mutex;
#else
    int fd = -1;
#endif
    uint64_t file_size = 0;
    uint64_t payload_offset = 0;
    uint64_t payload_size = 0;
    std::string path_bytes;
    std::vector<RawEntry> entries;

    ~HercPackArchive() {
#ifdef _WIN32
        if (fd >= 0) _close(fd);
#else
        if (fd >= 0) ::close(fd);
#endif
    }
};

namespace {
int open_readonly(const std::string& path) {
#ifdef _WIN32
    const std::filesystem::path wide = std::filesystem::u8path(path);
    return _wopen(wide.c_str(), _O_RDONLY | _O_BINARY);
#else
    int fd;
    do { fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC); } while (fd < 0 && errno == EINTR);
    return fd;
#endif
}
bool stat_size(int fd, uint64_t* out) {
#ifdef _WIN32
    struct _stat64 st {};
    if (_fstat64(fd, &st) != 0 || st.st_size < 0) return false;
    *out = uint64_t(st.st_size);
    return true;
#else
    struct stat st {};
    if (fstat(fd, &st) != 0 || st.st_size < 0) return false;
    *out = uint64_t(st.st_size);
    return true;
#endif
}
bool read_exact_at(HercPackArchive* archive, uint64_t offset, void* dst, size_t n) {
    if (!archive || archive->fd < 0) return false;
    if (offset > archive->file_size || n > archive->file_size - offset) return false;
    const uint64_t req_offset = offset;
    const size_t req_n = n;
    const bool high = req_offset > 0x7FFFFFFFull ||
                      (req_n && req_offset > UINT64_MAX - req_n) ||
                      (req_n && req_offset + req_n > 0x80000000ull);
    const uint64_t hi_t0 = high ? herc_tel_now_ms() : 0;
    auto* p = static_cast<uint8_t*>(dst);
    auto note_fail = [&](int err) {
        if (high) {
            uint64_t k = g_tel_hi_fail.fetch_add(1);
            if (k < 8)
                herc_tel_event("archive_read_hi", "ok=0 off=%llu size=%zu errno=%d path=%s",
                               (unsigned long long)req_offset, req_n, err,
                               archive->path.c_str());
        } else {
            uint64_t k = g_tel_read_fail.fetch_add(1);
            if (k < 16)
                herc_tel_event("archive_read_fail", "off=%llu size=%zu errno=%d path=%s",
                               (unsigned long long)req_offset, req_n, err,
                               archive->path.c_str());
        }
    };
    while (n) {
        ssize_t got;
#ifdef _WIN32
        std::lock_guard<std::mutex> lock(archive->io_mutex);
        if (_lseeki64(archive->fd, static_cast<__int64>(offset), SEEK_SET) < 0) { note_fail(errno); return false; }
        const unsigned want = static_cast<unsigned>(std::min<size_t>(n, 1u << 20));
        got = _read(archive->fd, p, want);
#else
        got = ::pread(archive->fd, p, n, static_cast<off_t>(offset));
#endif
        if (got < 0) {
            if (errno == EINTR) continue;
            note_fail(errno);
            return false;
        }
        if (got == 0) { note_fail(0); return false; }
        p += got;
        offset += uint64_t(got);
        n -= size_t(got);
    }
    if (high) {
        uint64_t k = g_tel_hi_ok.fetch_add(1);
        if (k < 8)
            herc_tel_event("archive_read_hi", "ok=1 off=%llu size=%zu ms=%llu path=%s",
                           (unsigned long long)req_offset, req_n,
                           (unsigned long long)(herc_tel_now_ms() - hi_t0),
                           archive->path.c_str());
    }
    return true;
}

int find_path_in(const HercPackArchive* archive, std::string_view wanted) {
    // Lower bound over the sorted immutable path table. Path views are
    // compared bytewise, matching the builder's unsigned byte ordering.
    uint64_t lo = 0, hi = archive->entries.size();
    while (lo < hi) {
        const uint64_t mid = lo + (hi - lo) / 2;
        const RawEntry& e = archive->entries[size_t(mid)];
        const std::string_view path(archive->path_bytes.data() + e.path_offset, e.path_len);
        const int cmp = path.compare(wanted);
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo < archive->entries.size()) {
        const RawEntry& e = archive->entries[size_t(lo)];
        const std::string_view path(archive->path_bytes.data() + e.path_offset, e.path_len);
        if (path == wanted) return int(lo);
    }
    return -1;
}

std::string normalize_prefix(const char* prefix) {
    if (!prefix) return {};
    std::string result(prefix);
    while (!result.empty() && result.back() == '/') result.pop_back();
    return result;
}
bool path_has_prefix(std::string_view path, std::string_view prefix) {
    if (prefix.empty()) return true;
    if (path == prefix) return true;
    return path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 &&
           path[prefix.size()] == '/';
}
uint64_t prefix_lower_bound(const HercPackArchive* archive, std::string_view prefix) {
    uint64_t lo = 0, hi = archive->entries.size();
    while (lo < hi) {
        const uint64_t mid = lo + (hi - lo) / 2;
        const RawEntry& e = archive->entries[size_t(mid)];
        const std::string_view path(archive->path_bytes.data() + e.path_offset, e.path_len);
        if (path.compare(prefix) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

void fill_info(const HercPackArchive* archive, uint64_t index, HercPackEntryInfo* out) {
    if (!out) return;
    const RawEntry& e = archive->entries[size_t(index)];
    out->path = archive->path_bytes.data() + e.path_offset;
    out->data_offset = e.data_offset;
    out->size = e.data_size;
    out->crc32 = e.crc32;
    out->flags = e.flags;
    out->index = index;
}
} // namespace

extern "C" {

int herc_pack_archive_open(const char* path, HercPackArchive** out,
                           char* error, size_t error_capacity) {
    if (out) *out = nullptr;
    if (error && error_capacity) error[0] = '\0';
    if (!out || !path || !path[0]) {
        set_error(error, error_capacity, "archive path is empty");
        return 0;
    }
    auto archive = std::unique_ptr<HercPackArchive>(new (std::nothrow) HercPackArchive());
    if (!archive) {
        set_error(error, error_capacity, "archive allocation failed");
        return 0;
    }
    ArchiveOpenTelemetry tel;
    tel.path = path; tel.error = error; tel.t0 = herc_tel_now_ms();
    archive->path = path;
    archive->fd = open_readonly(archive->path);
    if (archive->fd < 0) {
        set_error(error, error_capacity, std::string("cannot open archive: ") + std::strerror(errno));
        return 0;
    }
    if (!stat_size(archive->fd, &archive->file_size) || archive->file_size < kHeaderSize) {
        set_error(error, error_capacity, "archive is truncated or unreadable");
        return 0;
    }
    uint8_t header[kHeaderSize];
    if (!read_exact_at(archive.get(), 0, header, sizeof header)) {
        set_error(error, error_capacity, "cannot read archive header");
        return 0;
    }
    if (std::memcmp(header, kMagic, sizeof kMagic) != 0) {
        set_error(error, error_capacity, "not a Hercules H3P archive (bad magic)");
        return 0;
    }
    const uint32_t version = get32(header + 8);
    const uint32_t header_size = get32(header + 12);
    if (version != kVersion || header_size != kHeaderSize) {
        set_error(error, error_capacity, "unsupported H3P header version/size");
        return 0;
    }
    const uint64_t declared_size = get64(header + 16);
    const uint64_t flags = get64(header + 24);
    const uint64_t entry_count = get64(header + 32);
    const uint64_t path_offset = get64(header + 40);
    const uint64_t path_size = get64(header + 48);
    const uint64_t entry_offset = get64(header + 56);
    const uint64_t entry_size = get64(header + 64);
    const uint64_t payload_offset = get64(header + 72);
    const uint64_t payload_size = get64(header + 80);
    const uint32_t header_crc = get32(header + 88);
    const uint32_t index_crc = get32(header + 92);
    for (size_t i = 96; i < kHeaderSize; ++i) {
        if (header[i] != 0) {
            set_error(error, error_capacity, "non-zero reserved header bytes");
            return 0;
        }
    }
    uint8_t header_for_crc[kHeaderSize];
    std::memcpy(header_for_crc, header, sizeof header_for_crc);
    std::memset(header_for_crc + 88, 0, 4);
    if (crc32_bytes(header_for_crc, sizeof header_for_crc) != header_crc) {
        set_error(error, error_capacity, "archive header CRC mismatch");
        return 0;
    }
    if (flags != 0) {
        set_error(error, error_capacity, "unsupported H3P flags");
        return 0;
    }
    if (declared_size != archive->file_size) {
        set_error(error, error_capacity, "archive file size does not match header");
        return 0;
    }
    if (entry_count == 0 || entry_count > kMaxEntries) {
        set_error(error, error_capacity, "invalid archive entry count");
        return 0;
    }
    if (path_offset != kHeaderSize || path_size == 0 || path_size > kMaxPathTable ||
        entry_count > std::numeric_limits<uint64_t>::max() / kEntrySize ||
        entry_size != entry_count * kEntrySize) {
        set_error(error, error_capacity, "invalid archive index sizes");
        return 0;
    }
    if (entry_offset != path_offset + path_size ||
        payload_offset < entry_offset + entry_size ||
        payload_offset % kPayloadAlignment != 0 ||
        payload_size != archive->file_size - payload_offset) {
        set_error(error, error_capacity, "invalid archive section offsets");
        return 0;
    }
    archive->payload_offset = payload_offset;
    archive->payload_size = payload_size;
    try {
        archive->path_bytes.resize(size_t(path_size));
        archive->entries.resize(size_t(entry_count));
    } catch (const std::exception&) {
        set_error(error, error_capacity, "archive index allocation failed");
        return 0;
    }
    std::vector<uint8_t> entry_bytes;
    try {
        entry_bytes.resize(size_t(entry_size));
    } catch (const std::exception&) {
        set_error(error, error_capacity, "archive entry table allocation failed");
        return 0;
    }
    if (!read_exact_at(archive.get(), path_offset, archive->path_bytes.data(), size_t(path_size)) ||
        !read_exact_at(archive.get(), entry_offset, entry_bytes.data(), size_t(entry_size))) {
        set_error(error, error_capacity, "cannot read archive index");
        return 0;
    }
    uint32_t computed_index_crc = crc32_bytes(archive->path_bytes.data(), archive->path_bytes.size());
    computed_index_crc = crc32_update(computed_index_crc, entry_bytes.data(), entry_bytes.size());
    if (computed_index_crc != index_crc) {
        set_error(error, error_capacity, "archive index CRC mismatch");
        return 0;
    }
    std::string previous_path;
    bool have_previous = false;
    for (uint64_t i = 0; i < entry_count; ++i) {
        const uint8_t* p = entry_bytes.data() + size_t(i) * kEntrySize;
        RawEntry e;
        e.path_offset = get32(p + 0);
        e.crc32 = get32(p + 4);
        e.data_offset = get64(p + 8);
        e.data_size = get64(p + 16);
        e.path_len = get16(p + 24);
        e.flags = get16(p + 26);
        e.reserved = get32(p + 28);
        if (e.reserved != 0 || e.flags != 0) {
            set_error(error, error_capacity, "reserved entry fields are non-zero");
            return 0;
        }
        if (e.path_len == 0 || e.path_offset > path_size ||
            uint64_t(e.path_len) + 1 > path_size - e.path_offset ||
            archive->path_bytes[size_t(e.path_offset) + e.path_len] != '\0') {
            set_error(error, error_capacity, "archive path entry is out of range or unterminated");
            return 0;
        }
        const std::string_view path(archive->path_bytes.data() + e.path_offset, e.path_len);
        if (!safe_relative_path(path)) {
            set_error(error, error_capacity, "archive contains an unsafe path");
            return 0;
        }
        if (have_previous && !(previous_path < path)) {
            set_error(error, error_capacity, "archive paths are not strictly sorted and unique");
            return 0;
        }
        previous_path.assign(path.data(), path.size());
        have_previous = true;
        if (e.data_offset < payload_offset || e.data_size > archive->file_size - payload_offset ||
            e.data_offset > archive->file_size || e.data_size > archive->file_size - e.data_offset) {
            set_error(error, error_capacity, "archive payload range is out of bounds");
            return 0;
        }
        archive->entries[size_t(i)] = e;
    }
    // Reject overlapping payload intervals (zero-length entries do not occupy
    // bytes and are allowed at any in-range offset). This is independent of
    // path order, so sort a small offset view rather than requiring builder
    // payload order.
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    try {
        ranges.reserve(size_t(entry_count));
        for (const RawEntry& e : archive->entries)
            if (e.data_size) ranges.emplace_back(e.data_offset, e.data_offset + e.data_size);
    } catch (const std::exception&) {
        set_error(error, error_capacity, "archive validation allocation failed");
        return 0;
    }
    std::sort(ranges.begin(), ranges.end());
    for (size_t i = 1; i < ranges.size(); ++i) {
        if (ranges[i].first < ranges[i - 1].second) {
            set_error(error, error_capacity, "archive payload entries overlap");
            return 0;
        }
    }
    tel.ok = true;
    tel.size = archive->file_size;
    tel.entries = uint64_t(archive->entries.size());
    tel.payload_offset = archive->payload_offset;
    *out = archive.release();
    return 1;
}

void herc_pack_archive_close(HercPackArchive* archive) {
    delete archive;
}

int herc_pack_archive_locate_in_dir(const char* pack_directory, char* out_path,
                                    size_t out_capacity) {
    if (out_path && out_capacity) out_path[0] = '\0';
    if (!pack_directory || !pack_directory[0] || !out_path || !out_capacity) return 0;
    try {
        namespace fs = std::filesystem;
        const fs::path dir = fs::u8path(pack_directory);
        std::error_code ec;
        if (!fs::is_directory(dir, ec) || ec) return 0;
        std::vector<fs::path> candidates;
        const std::string base = dir.filename().u8string();
        if (!base.empty()) candidates.push_back(dir / fs::u8path(base + ".h3p"));
        candidates.push_back(dir / "pack.h3p");
        for (const fs::path& candidate : candidates) {
            std::error_code sec;
            if (fs::is_regular_file(candidate, sec) && !sec) {
                const std::string text = candidate.u8string();
                if (text.size() + 1 <= out_capacity) {
                    std::memcpy(out_path, text.c_str(), text.size() + 1);
                    return 1;
                }
                return 0;
            }
        }
        std::vector<std::string> names;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path p = it->path();
            if (p.extension() != ".h3p") continue;
            std::error_code sec;
            if (fs::is_regular_file(p, sec) && !sec) names.push_back(p.u8string());
        }
        if (ec || names.empty()) return 0;
        std::sort(names.begin(), names.end());
        if (names.front().size() + 1 > out_capacity) return 0;
        std::memcpy(out_path, names.front().c_str(), names.front().size() + 1);
        return 1;
    } catch (...) {
        return 0;
    }
}

uint64_t herc_pack_archive_entry_count(const HercPackArchive* archive) {
    return archive ? uint64_t(archive->entries.size()) : 0;
}

int herc_pack_archive_entry_get(const HercPackArchive* archive, uint64_t index,
                                HercPackEntryInfo* out_info) {
    if (!archive || index >= archive->entries.size()) return 0;
    fill_info(archive, index, out_info);
    return 1;
}

int herc_pack_archive_find(const HercPackArchive* archive, const char* path,
                           HercPackEntryInfo* out_info) {
    if (!archive || !path || !path[0]) return 0;
    const int found = find_path_in(archive, std::string_view(path));
    if (found < 0) return 0;
    fill_info(archive, uint64_t(found), out_info);
    return 1;
}

int herc_pack_archive_has_prefix(const HercPackArchive* archive, const char* prefix) {
    if (!archive || !prefix) return 0;
    const std::string normalized = normalize_prefix(prefix);
    if (normalized.empty()) return !archive->entries.empty();
    uint64_t at = prefix_lower_bound(archive, normalized);
    if (at >= archive->entries.size()) return 0;
    const RawEntry& e = archive->entries[size_t(at)];
    const std::string_view path(archive->path_bytes.data() + e.path_offset, e.path_len);
    return path_has_prefix(path, normalized) ? 1 : 0;
}

int64_t herc_pack_archive_enumerate_prefix(const HercPackArchive* archive,
                                           const char* prefix,
                                           HercPackEnumCallback callback,
                                           void* user) {
    if (!archive || !prefix || !callback) return -1;
    const std::string normalized = normalize_prefix(prefix);
    uint64_t at = normalized.empty() ? 0 : prefix_lower_bound(archive, normalized);
    int64_t count = 0;
    for (; at < archive->entries.size(); ++at) {
        const RawEntry& e = archive->entries[size_t(at)];
        const std::string_view path(archive->path_bytes.data() + e.path_offset, e.path_len);
        if (!path_has_prefix(path, normalized)) break;
        HercPackEntryInfo info{};
        fill_info(archive, at, &info);
        ++count;
        if (callback(&info, user) != 0) return -1;
    }
    return count;
}

int herc_pack_archive_read_entry(const HercPackArchive* archive, uint64_t index,
                                 uint64_t max_size, uint8_t** out_data,
                                 size_t* out_size, char* error,
                                 size_t error_capacity) {
    if (out_data) *out_data = nullptr;
    if (out_size) *out_size = 0;
    if (error && error_capacity) error[0] = '\0';
    if (!archive || !out_data || !out_size || index >= archive->entries.size()) {
        set_error(error, error_capacity, "invalid archive read request");
        return 0;
    }
    const RawEntry& e = archive->entries[size_t(index)];
    auto log_entry_fail = [&](const char* why) {
        uint64_t k = g_tel_entry_fail.fetch_add(1);
        if (k < 32)
            herc_tel_event("archive_entry_fail", "idx=%llu off=%llu size=%llu why=%s",
                           (unsigned long long)index,
                           (unsigned long long)e.data_offset,
                           (unsigned long long)e.data_size, why);
    };
    if (e.data_size > max_size || e.data_size > std::numeric_limits<size_t>::max()) {
        set_error(error, error_capacity, "archive entry exceeds bounded read size");
        log_entry_fail("bounded");
        return 0;
    }
    const size_t size = size_t(e.data_size);
    uint8_t* buffer = nullptr;
    if (size) {
        buffer = static_cast<uint8_t*>(std::malloc(size));
        if (!buffer) {
            set_error(error, error_capacity, "archive read allocation failed");
            log_entry_fail("alloc");
            return 0;
        }
        if (!read_exact_at(const_cast<HercPackArchive*>(archive), e.data_offset, buffer, size)) {
            std::free(buffer);
            set_error(error, error_capacity, "archive payload read failed (short read)");
            log_entry_fail("short_read");
            return 0;
        }
        if (crc32_bytes(buffer, size) != e.crc32) {
            std::free(buffer);
            set_error(error, error_capacity, "archive payload CRC mismatch");
            log_entry_fail("crc");
            return 0;
        }
    } else if (e.crc32 != 0) {
        set_error(error, error_capacity, "archive empty entry has non-zero CRC");
        return 0;
    }
    *out_data = buffer;
    *out_size = size;
    return 1;
}

int herc_pack_archive_read_file(const HercPackArchive* archive, const char* path,
                                uint64_t max_size, uint8_t** out_data,
                                size_t* out_size, char* error,
                                size_t error_capacity) {
    if (out_data) *out_data = nullptr;
    if (out_size) *out_size = 0;
    if (error && error_capacity) error[0] = '\0';
    if (!archive || !path || !path[0]) {
        set_error(error, error_capacity, "invalid archive file read request");
        return 0;
    }
    const int found = find_path_in(archive, std::string_view(path));
    if (found < 0) {
        set_error(error, error_capacity, "archive file not found");
        return 0;
    }
    return herc_pack_archive_read_entry(archive, uint64_t(found), max_size, out_data,
                                        out_size, error, error_capacity);
}

void herc_pack_archive_free(void* data) {
    std::free(data);
}

int herc_pack_archive_read_at(const HercPackArchive* archive, uint64_t offset,
                              void* destination, size_t size) {
    if (!archive || (!destination && size)) return 0;
    if (offset > archive->file_size || size > archive->file_size - offset) return 0;
    if (!size) return 1;
    return read_exact_at(const_cast<HercPackArchive*>(archive), offset, destination, size) ? 1 : 0;
}

} // extern "C"
