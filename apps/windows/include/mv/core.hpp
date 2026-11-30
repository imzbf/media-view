#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>
#include <nlohmann/json.hpp>

namespace mv {
namespace fs = std::filesystem;
using Json = nlohmann::json;
struct Cancelled : std::runtime_error { Cancelled() : std::runtime_error("操作已取消") {} };
void check_cancelled(std::stop_token stop);
std::string utf8(std::wstring_view value);
std::wstring wide(std::string_view value);
std::string sha256(std::string_view value);
int ordinal_compare(std::wstring_view a, std::wstring_view b, bool ignore_case = false);
bool path_equal(const fs::path& a, const fs::path& b);
struct PathLess { bool operator()(const std::wstring& a, const std::wstring& b) const; };
fs::path normalize_root(const fs::path& path);
bool valid_relative(std::wstring_view path);
std::optional<std::wstring> relative_path(const fs::path& root, const fs::path& path);
fs::path resolve_path(const fs::path& root, std::wstring_view relative);
std::string root_key(const fs::path& root);
std::string record_key(std::string_view key);
int natural_compare(std::wstring_view a, std::wstring_view b);

enum class MediaKind { Image, Video };
struct MediaEntry {
    fs::path path;
    MediaKind kind = MediaKind::Image;
    std::wstring relative_path;
    std::int64_t length = 0;
    std::int64_t modified_ticks = 0; // .NET UTC ticks, 100 ns since 0001-01-01.
};
// Equality covers identity and both timestamps as well as size: a same-path,
// same-size replacement must invalidate cached hashes and pending deletions.
struct FileStamp {
    std::int64_t length = 0;
    std::int64_t modified_ticks = 0;
    std::string identity;
    std::int64_t change_ticks = 0;
    bool operator==(const FileStamp&) const = default;
    std::string key() const;
};
enum class LibrarySort { NameAscending, NameDescending, ModifiedNewest, ModifiedOldest };
std::vector<MediaEntry> sort_media(std::vector<MediaEntry> entries, LibrarySort order = LibrarySort::NameAscending, std::stop_token stop = {});
std::vector<MediaEntry> search_media(std::span<const MediaEntry> entries, std::wstring_view query, std::stop_token stop = {});

struct PointD { double x = 0, y = 0; bool operator==(const PointD&) const = default; };
struct SizeD { double width = 0, height = 0; bool operator==(const SizeD&) const = default; };
struct RectD { double x = 0, y = 0, width = 0, height = 0; bool contains(PointD p) const; };
struct Orientation2D {
    int a = 1, b = 0, c = 0, d = 1;
    PointD apply(PointD p) const;
    PointD inverse(PointD p) const;
    Orientation2D then(Orientation2D next) const;
    bool operator==(const Orientation2D&) const = default;
};
enum class CanvasMode { Fit, ActualSize, Custom };
struct CanvasGeometry {
    SizeD image_size, viewport_size;
    double backing_scale = 1, scale = 1;
    PointD offset;
    CanvasMode mode = CanvasMode::Fit;
    Orientation2D orientation;
    bool has_image() const;
    SizeD oriented_image_size() const;
    double fit_scale() const;
    RectD image_frame() const;
    void set_image(SizeD size, bool reset_transform = true);
    void resize(SizeD size, double backing);
    void fit();
    void actual_size();
    void zoom(double factor, PointD anchor);
    void pan(PointD delta);
    void rotate(bool clockwise);
    void mirror(bool horizontal);
    void reset_orientation();
    PointD image_point(PointD point) const;
private:
    void set_orientation(Orientation2D value);
    void clamp_offset();
};

// Storage callbacks run on a worker for saves. The implementation must atomically
// replace a record and retain the previous record on failure.
struct RecordCallbacks {
    std::function<std::optional<Json>(std::string_view category, std::string_view key)> load;
    std::function<void(std::string_view category, std::string_view key, const Json& value)> save;
};
enum class SaveState { Saved, Saving, Failed };
class RecordWriter {
public:
    explicit RecordWriter(std::function<void(const Json&)> save = {});
    ~RecordWriter();
    RecordWriter(const RecordWriter&) = delete;
    RecordWriter& operator=(const RecordWriter&) = delete;
    void update(Json value);
    void retry();
    bool flush();
    SaveState state() const;
    std::string error() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

enum class PhotoSelectionStatus { Pending, Picked, Skipped };
enum class SelectionFilter { All, Pending, Picked, Skipped };
struct SelectionCounts { int all = 0, pending = 0, picked = 0, skipped = 0; int reviewed() const { return picked + skipped; } };
struct SelectionRecord {
    int version = 1;
    fs::path root_path;
    std::map<std::wstring, PhotoSelectionStatus, PathLess> marks;
    std::optional<std::wstring> last_path;
    SelectionFilter filter = SelectionFilter::Pending;
    bool shows_grid = false, auto_advance = true;
};
Json selection_to_json(const SelectionRecord& value);
SelectionRecord selection_from_json(const Json& value, const fs::path& root);
class SelectionSession {
public:
    explicit SelectionSession(fs::path root, RecordCallbacks records = {}, std::optional<SelectionRecord> restored = std::nullopt);
    const fs::path& root() const { return root_; }
    const SelectionRecord& record() const { return record_; }
    const std::vector<MediaEntry>& photos() const { return photos_; }
    const std::vector<MediaEntry>& visible_photos() const { return visible_; }
    const std::vector<MediaEntry>& picked_photos() const { return picked_; }
    const std::set<std::wstring, PathLess>& missing_paths() const { return missing_; }
    const MediaEntry* current_photo() const;
    const SelectionCounts& counts() const { return counts_; }
    int missing_picked_count() const { return missing_picked_; }
    SelectionFilter filter() const { return record_.filter; }
    bool shows_grid() const { return record_.shows_grid; }
    bool auto_advance() const { return record_.auto_advance; }
    bool can_undo() const { return !undo_.empty(); }
    bool can_redo() const { return !redo_.empty(); }
    SaveState save_state() const { return writer_.state(); }
    std::string save_error() const { return writer_.error(); }
    PhotoSelectionStatus status_of(const fs::path& path) const;
    void update_photos(std::vector<MediaEntry> entries, bool complete = true);
    void set_filter(SelectionFilter filter);
    void open_photo(const fs::path& path);
    void set_grid(bool value);
    void toggle_grid();
    void set_auto_advance(bool value);
    void move(int delta);
    bool mark(PhotoSelectionStatus status, std::optional<fs::path> path = std::nullopt);
    void undo();
    void redo();
    void retry_save() { writer_.retry(); }
    bool flush() { return writer_.flush(); }
private:
    struct Location { SelectionFilter filter; bool grid; std::optional<fs::path> path; };
    struct Edit { std::wstring path; PhotoSelectionStatus before, after; Location from, to; };
    fs::path root_;
    SelectionRecord record_;
    std::vector<MediaEntry> available_, photos_, visible_, picked_;
    std::set<std::wstring, PathLess> missing_;
    std::optional<fs::path> current_;
    SelectionCounts counts_;
    int missing_picked_ = 0;
    bool completed_scan_ = false, restored_position_ = false;
    std::vector<Edit> undo_, redo_;
    RecordWriter writer_;
    Location location() const;
    void restore_location(const Location& location);
    void rebuild();
    void set_mark(std::wstring_view relative, PhotoSelectionStatus status);
    void remember_and_save();
};

enum class DuplicateMatch { Exact, Similar };
enum class DuplicateFilter { All, Exact, Similar, Ignored };
struct DuplicateFrame {
    std::uint64_t hash = 0;
    std::array<std::uint8_t, 1024> luminance{};
    std::array<std::uint8_t, 192> colors{};
    bool matches(const DuplicateFrame& other, bool video = false) const;
};
DuplicateFrame duplicate_frame_from_bgra(std::span<const std::uint8_t> pixels, int stride = 128);
struct DuplicateVisual {
    int width = 0, height = 0;
    std::optional<double> duration_seconds;
    std::vector<DuplicateFrame> frames;
    bool valid() const;
    std::optional<std::uint64_t> index_hash() const;
    bool matches(const DuplicateVisual& other) const;
};
struct DuplicateFile {
    std::wstring path; // Safe root-relative path, with '/' separators.
    MediaKind kind = MediaKind::Image;
    FileStamp stamp;
    std::optional<std::string> digest;
    std::optional<DuplicateVisual> visual;
    std::wstring identity() const;
};
struct DuplicateGroup {
    std::string id;
    DuplicateMatch match = DuplicateMatch::Exact;
    std::vector<DuplicateFile> files;
};
DuplicateGroup make_duplicate_group(std::vector<DuplicateFile> files, DuplicateMatch match);
std::vector<DuplicateGroup> group_duplicates(std::span<const DuplicateFile> files, std::stop_token stop = {});
struct DuplicateIssue { fs::path path; std::string message; };
struct DuplicateProgress { std::string phase; int completed = 0, total = 0; };
struct DuplicateScanResult { std::vector<DuplicateGroup> groups; std::vector<DuplicateIssue> issues; int file_count = 0; };
struct DuplicateCleanupResult { std::set<std::wstring, PathLess> removed; std::vector<DuplicateIssue> issues; bool cancelled = false; };
struct DuplicateDecision { bool ignored = false; std::set<std::wstring, PathLess> removals; };
struct DuplicateReviewRecord {
    int version = 1;
    fs::path root_path;
    std::map<std::string, DuplicateDecision> decisions;
    std::optional<std::string> group_id;
    std::optional<std::wstring> path;
    DuplicateFilter filter = DuplicateFilter::All;
};
Json review_to_json(const DuplicateReviewRecord& value);
DuplicateReviewRecord review_from_json(const Json& value, const fs::path& root);
Json duplicate_file_to_json(const DuplicateFile& value);
DuplicateFile duplicate_file_from_json(const Json& value);
std::int64_t parse_datetime_ticks(std::string_view value);
std::string format_datetime_ticks(std::int64_t ticks);
struct DuplicateCallbacks {
    std::function<std::vector<MediaEntry>(const fs::path&, std::stop_token)> catalog;
    std::function<FileStamp(const fs::path&)> read_stamp;
    std::function<std::string(const fs::path&, std::stop_token)> hash_file;
    std::function<DuplicateVisual(const MediaEntry&, std::stop_token)> analyze;
    std::function<void(const fs::path&, const FileStamp&)> trash;
    std::function<std::size_t()> skipped_paths;
};
// Bump when decoding, pixel normalization or fingerprint construction changes.
inline constexpr std::string_view visual_cache_revision = "wic-mf-v1-dct-v1";
DuplicateScanResult scan_duplicates(const fs::path& root, const DuplicateCallbacks& files,
    const RecordCallbacks& records = {}, std::function<void(const DuplicateProgress&)> progress = {}, std::stop_token stop = {});
DuplicateCleanupResult clean_duplicates(const fs::path& root, std::span<const DuplicateGroup> groups,
    const std::set<std::wstring, PathLess>& removals, const DuplicateCallbacks& files,
    std::function<void(const DuplicateProgress&)> progress = {}, std::stop_token stop = {});
class DuplicateSession {
public:
    explicit DuplicateSession(fs::path root, RecordCallbacks records = {}, std::optional<DuplicateReviewRecord> restored = std::nullopt);
    const fs::path& root() const { return root_; }
    const DuplicateReviewRecord& record() const { return record_; }
    const std::vector<DuplicateGroup>& groups() const { return groups_; }
    const std::vector<DuplicateIssue>& issues() const { return issues_; }
    std::vector<const DuplicateGroup*> visible_groups() const;
    std::vector<DuplicateFile> pending_files() const;
    const DuplicateGroup* selected_group() const;
    const DuplicateFile* selected_file() const;
    int file_count() const { return file_count_; }
    DuplicateFilter filter() const { return record_.filter; }
    bool has_completed() const { return completed_; }
    bool busy() const { return busy_; }
    bool can_review() const { return completed_ && !busy_; }
    bool can_clean() const { return can_review() && !pending_files().empty(); }
    SaveState save_state() const { return writer_.state(); }
    std::string save_error() const { return writer_.error(); }
    void set_busy(bool value) { busy_ = value; }
    void apply_scan_result(DuplicateScanResult result);
    void apply_cleanup_result(const DuplicateCleanupResult& result);
    void select_group(std::string_view id);
    void select_file(std::wstring_view path);
    void set_filter(DuplicateFilter filter);
    bool is_removal(std::wstring_view path) const;
    bool is_ignored() const;
    bool set_removal(std::wstring_view path, bool selected);
    void keep_only(std::wstring_view path);
    void toggle_ignored();
    void retry_save() { writer_.retry(); }
    bool flush() { return writer_.flush(); }
private:
    fs::path root_;
    DuplicateReviewRecord record_;
    std::vector<DuplicateGroup> groups_;
    std::vector<DuplicateIssue> issues_;
    int file_count_ = 0;
    bool completed_ = false, busy_ = false;
    RecordWriter writer_;
    void reconcile();
    void save();
};
} // namespace mv
