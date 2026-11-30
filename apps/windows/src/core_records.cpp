#include <mv/core.hpp>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <limits>
#include <mutex>
#include <thread>

namespace mv {
namespace {
// 64-bit fingerprints can exceed double's exact integer range. Keep JSON
// numeric values integral instead of accepting rounded floating-point values.
std::int64_t integer(const Json& value, std::int64_t low = 0, std::int64_t high = INT64_MAX) {
    std::int64_t result;
    if (value.is_number_unsigned()) { auto unsigned_value = value.get<std::uint64_t>(); if (unsigned_value > static_cast<std::uint64_t>(high)) throw std::runtime_error("记录整数超出范围"); result = static_cast<std::int64_t>(unsigned_value); }
    else if (value.is_number_integer()) result = value.get<std::int64_t>();
    else throw std::runtime_error("记录需要整数");
    if (result < low || result > high) throw std::runtime_error("记录整数超出范围");
    return result;
}
std::uint64_t unsigned_integer(const Json& value) {
    if (value.is_number_unsigned()) return value.get<std::uint64_t>();
    if (value.is_number_integer()) { auto result = value.get<std::int64_t>(); if (result >= 0) return static_cast<std::uint64_t>(result); }
    throw std::runtime_error("记录需要无符号整数");
}
template<class E, std::size_t N> E enum_value(const Json& value, const std::array<std::string_view, N>& names) {
    if (value.is_string()) { auto text = value.get<std::string>(); for (std::size_t i = 0; i < N; ++i) if (text == names[i]) return static_cast<E>(i); }
    else if (value.is_number_integer()) return static_cast<E>(integer(value, 0, N - 1));
    throw std::runtime_error("记录枚举无效");
}
constexpr std::array<std::string_view, 3> status_names{"Pending","Picked","Skipped"};
constexpr std::array<std::string_view, 4> filter_names{"All","Pending","Picked","Skipped"};
constexpr std::array<std::string_view, 4> duplicate_filter_names{"All","Exact","Similar","Ignored"};
constexpr std::array<std::string_view, 2> kind_names{"Image","Video"};
std::optional<std::wstring> optional_path(const Json& value, std::string_view key) {
    auto it = value.find(key); if (it == value.end() || it->is_null()) return {};
    auto result = wide(it->get<std::string>()); if (!valid_relative(result)) throw std::runtime_error("记录路径无效，原记录已保留。"); return result;
}
std::string base64(std::span<const std::uint8_t> value) {
    constexpr char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result; result.reserve((value.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < value.size(); i += 3) {
        auto v = static_cast<unsigned>(value[i]) << 16; if (i + 1 < value.size()) v |= static_cast<unsigned>(value[i + 1]) << 8; if (i + 2 < value.size()) v |= value[i + 2];
        result.push_back(chars[(v >> 18) & 63]); result.push_back(chars[(v >> 12) & 63]); result.push_back(i + 1 < value.size() ? chars[(v >> 6) & 63] : '='); result.push_back(i + 2 < value.size() ? chars[v & 63] : '=');
    }
    return result;
}
template<std::size_t N> std::array<std::uint8_t, N> unbase64(const Json& value) {
    auto text = value.get<std::string>();
    if (text.size() != (N + 2) / 3 * 4) throw std::runtime_error("指纹长度无效");
    auto digit = [](char c) -> int { if (c >= 'A' && c <= 'Z') return c - 'A'; if (c >= 'a' && c <= 'z') return c - 'a' + 26; if (c >= '0' && c <= '9') return c - '0' + 52; if (c == '+') return 62; if (c == '/') return 63; return -1; };
    std::array<std::uint8_t,N> result{}; std::size_t output = 0;
    for (std::size_t i = 0; i < text.size(); i += 4) {
        int a = digit(text[i]), b = digit(text[i + 1]), c = text[i + 2] == '=' ? 0 : digit(text[i + 2]), d = text[i + 3] == '=' ? 0 : digit(text[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0 || (i + 4 != text.size() && (text[i + 2] == '=' || text[i + 3] == '='))) throw std::runtime_error("指纹 Base64 无效");
        unsigned v = (a << 18) | (b << 12) | (c << 6) | d;
        if (output < N) result[output++] = static_cast<std::uint8_t>(v >> 16);
        if (output < N) { if (text[i + 2] == '=') throw std::runtime_error("指纹 Base64 无效"); result[output++] = static_cast<std::uint8_t>(v >> 8); }
        if (output < N) { if (text[i + 3] == '=') throw std::runtime_error("指纹 Base64 无效"); result[output++] = static_cast<std::uint8_t>(v); }
    }
    if (base64(result) != text) throw std::runtime_error("指纹 Base64 无效");
    return result;
}
bool contains_photo(std::span<const MediaEntry> photos, const fs::path& path) { return std::any_of(photos.begin(), photos.end(), [&](const auto& p) { return path_equal(p.path, path); }); }
SelectionRecord load_selection(const fs::path& root, const RecordCallbacks& records, const std::optional<SelectionRecord>& restored) {
    if (restored) return selection_from_json(selection_to_json(*restored), root);
    if (records.load) if (auto value = records.load("Selections", root_key(root))) return selection_from_json(*value, root);
    SelectionRecord record; record.root_path = root; return record;
}
} // namespace

struct RecordWriter::Impl {
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::function<void(const Json&)> save;
    Json latest;
    std::uint64_t revision = 0, saved = 0;
    bool stopping = false, requested = false, active = false;
    SaveState state = SaveState::Saved;
    std::string error;
    std::thread worker;
    explicit Impl(std::function<void(const Json&)> callback) : save(std::move(callback)), worker([this] { run(); }) {}
    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            condition.wait(lock, [&] { return stopping || requested; });
            if (stopping) return;
            if (saved == revision) { requested = false; state = SaveState::Saved; condition.notify_all(); continue; }
            // Save outside the mutex. Only this captured revision is acknowledged;
            // edits arriving during I/O remain queued as the latest snapshot.
            Json snapshot = latest; auto writing = revision; active = true; requested = false; state = SaveState::Saving; error.clear();
            lock.unlock();
            std::string failure;
            try { if (save) save(snapshot); } catch (const std::exception& e) { failure = e.what(); } catch (...) { failure = "保存记录失败"; }
            lock.lock(); active = false;
            // Preserve pending data on failure; a new edit or explicit retry
            // resumes writing without a tight retry loop against broken storage.
            if (!failure.empty()) { state = SaveState::Failed; error = std::move(failure); requested = false; }
            else { saved = writing; requested = saved != revision; state = requested ? SaveState::Saving : SaveState::Saved; }
            condition.notify_all();
        }
    }
};
RecordWriter::RecordWriter(std::function<void(const Json&)> save) : impl_(std::make_unique<Impl>(std::move(save))) {}
RecordWriter::~RecordWriter() {
    flush();
    { std::lock_guard lock(impl_->mutex); impl_->stopping = true; impl_->condition.notify_all(); }
    impl_->worker.join();
}
void RecordWriter::update(Json value) { std::lock_guard lock(impl_->mutex); impl_->latest = std::move(value); ++impl_->revision; impl_->requested = true; impl_->state = SaveState::Saving; impl_->error.clear(); impl_->condition.notify_all(); }
void RecordWriter::retry() { std::lock_guard lock(impl_->mutex); if (impl_->saved != impl_->revision) { impl_->requested = true; impl_->state = SaveState::Saving; impl_->error.clear(); impl_->condition.notify_all(); } }
bool RecordWriter::flush() { retry(); std::unique_lock lock(impl_->mutex); impl_->condition.wait(lock, [&] { return impl_->saved == impl_->revision || (impl_->state == SaveState::Failed && !impl_->active); }); return impl_->state != SaveState::Failed; }
SaveState RecordWriter::state() const { std::lock_guard lock(impl_->mutex); return impl_->state; }
std::string RecordWriter::error() const { std::lock_guard lock(impl_->mutex); return impl_->error; }

Json selection_to_json(const SelectionRecord& value) {
    Json marks = Json::object(); for (const auto& [path,status] : value.marks) marks[utf8(path)] = status_names.at(static_cast<std::size_t>(status));
    return Json{{"Version",value.version},{"RootPath",utf8(value.root_path.native())},{"Marks",marks},{"LastPath",value.last_path ? Json(utf8(*value.last_path)) : Json(nullptr)},
        {"Filter",filter_names.at(static_cast<std::size_t>(value.filter))},{"ShowsGrid",value.shows_grid},{"AutoAdvance",value.auto_advance}};
}
SelectionRecord selection_from_json(const Json& value, const fs::path& root) {
    try {
        SelectionRecord result; result.version = static_cast<int>(integer(value.at("Version"),1,1)); result.root_path = wide(value.at("RootPath").get<std::string>());
        if (!path_equal(result.root_path, normalize_root(root)) || !value.at("Marks").is_object()) throw std::runtime_error("记录不属于此目录");
        for (auto it = value.at("Marks").begin(); it != value.at("Marks").end(); ++it) {
            auto path = wide(it.key()); if (!valid_relative(path) || result.marks.contains(path)) throw std::runtime_error("记录路径无效或重复");
            result.marks.emplace(std::move(path), enum_value<PhotoSelectionStatus>(it.value(), status_names));
        }
        result.last_path = optional_path(value,"LastPath"); result.filter = enum_value<SelectionFilter>(value.value("Filter",Json("Pending")), filter_names);
        result.shows_grid = value.value("ShowsGrid",false); result.auto_advance = value.value("AutoAdvance",true); return result;
    } catch (const std::exception&) { throw std::runtime_error("选片记录无法读取，原有记录已保留。请检查文件或重试。"); }
}
SelectionSession::SelectionSession(fs::path root, RecordCallbacks records, std::optional<SelectionRecord> restored)
    : root_(normalize_root(root)), record_(load_selection(root_,records,restored)), writer_([records,key = root_key(root_)](const Json& value) { if (records.save) records.save("Selections",key,value); }) {}
const MediaEntry* SelectionSession::current_photo() const { if (!current_) return nullptr; auto it = std::find_if(visible_.begin(),visible_.end(),[&](const auto& photo) { return path_equal(photo.path,*current_); }); return it == visible_.end() ? nullptr : &*it; }
PhotoSelectionStatus SelectionSession::status_of(const fs::path& path) const { auto relative = mv::relative_path(root_,path); if (relative) { auto it = record_.marks.find(*relative); if (it != record_.marks.end()) return it->second; } return PhotoSelectionStatus::Pending; }
void SelectionSession::update_photos(std::vector<MediaEntry> entries, bool complete) {
    available_.clear(); std::set<std::wstring,PathLess> known;
    for (auto& entry : entries) if (entry.kind == MediaKind::Image) if (auto relative = mv::relative_path(root_,entry.path)) if (known.insert(*relative).second) { entry.relative_path = *relative; available_.push_back(std::move(entry)); }
    completed_scan_ = complete; rebuild(); bool restored = false;
    if (!restored_position_ && record_.last_path) for (const auto& photo : visible_) if (ordinal_compare(photo.relative_path,*record_.last_path,true) == 0) { current_ = photo.path; restored_position_ = true; restored = true; break; }
    if (!restored && (!current_ || !contains_photo(visible_,*current_))) current_ = visible_.empty() ? std::optional<fs::path>{} : visible_.front().path;
    if (complete) restored_position_ = true;
}
void SelectionSession::rebuild() {
    photos_ = available_; std::set<std::wstring,PathLess> known; for (const auto& photo : available_) known.insert(photo.relative_path);
    missing_.clear(); missing_picked_ = 0;
    // An incremental scan cannot prove a marked photo is missing. Once complete,
    // retain missing marks as placeholders so refresh never discards decisions.
    if (completed_scan_) {
        std::vector<std::wstring> missing; for (const auto& [path,status] : record_.marks) if (!known.contains(path)) missing.push_back(path);
        std::sort(missing.begin(),missing.end(),[](const auto& a,const auto& b) { return natural_compare(a,b) < 0; });
        for (const auto& path : missing) { auto full = resolve_path(root_,path); missing_.insert(full.native()); photos_.push_back({full,MediaKind::Image,path,0,0}); }
    }
    counts_ = {}; visible_.clear(); picked_.clear();
    for (const auto& photo : photos_) {
        auto status = status_of(photo.path); ++counts_.all;
        if (status == PhotoSelectionStatus::Pending) ++counts_.pending;
        if (status == PhotoSelectionStatus::Picked) { ++counts_.picked; picked_.push_back(photo); if (missing_.contains(photo.path.native())) ++missing_picked_; }
        if (status == PhotoSelectionStatus::Skipped) ++counts_.skipped;
        if (record_.filter == SelectionFilter::All || static_cast<int>(record_.filter) == static_cast<int>(status) + 1) visible_.push_back(photo);
    }
}
void SelectionSession::set_filter(SelectionFilter filter) {
    if (record_.filter == filter && (filter != SelectionFilter::Picked || record_.shows_grid)) return;
    record_.filter = filter; record_.shows_grid = filter == SelectionFilter::Picked; rebuild();
    if (!current_ || !contains_photo(visible_,*current_)) current_ = visible_.empty() ? std::optional<fs::path>{} : visible_.front().path;
    remember_and_save();
}
void SelectionSession::open_photo(const fs::path& path) { if (!contains_photo(visible_,path)) return; current_ = path; record_.shows_grid = false; remember_and_save(); }
void SelectionSession::set_grid(bool value) { if (value && filter() != SelectionFilter::Picked) return; if (record_.shows_grid == value) return; record_.shows_grid = value; remember_and_save(); }
void SelectionSession::toggle_grid() { set_grid(!shows_grid()); }
void SelectionSession::set_auto_advance(bool value) { if (record_.auto_advance != value) { record_.auto_advance = value; remember_and_save(); } }
void SelectionSession::move(int delta) {
    if (visible_.empty()) return;
    std::ptrdiff_t index = 0;
    if (current_) { auto it = std::find_if(visible_.begin(),visible_.end(),[&](const auto& p) { return path_equal(p.path,*current_); }); if (it != visible_.end()) index = it - visible_.begin(); }
    index = std::clamp<std::ptrdiff_t>(index + delta,0,static_cast<std::ptrdiff_t>(visible_.size() - 1)); current_ = visible_[index].path; remember_and_save();
}
SelectionSession::Location SelectionSession::location() const { return {filter(),shows_grid(),current_}; }
void SelectionSession::set_mark(std::wstring_view path, PhotoSelectionStatus status) { if (status == PhotoSelectionStatus::Pending) record_.marks.erase(std::wstring(path)); else record_.marks[std::wstring(path)] = status; rebuild(); }
bool SelectionSession::mark(PhotoSelectionStatus status, std::optional<fs::path> path) {
    if (!path) path = current_; if (!path || !contains_photo(photos_,*path) || status_of(*path) == status) return false;
    auto relative = mv::relative_path(root_,*path); if (!relative) return false;
    auto before = status_of(*path); auto from = location(); auto previous = visible_; set_mark(*relative,status);
    if (current_ && path_equal(*current_,*path)) {
        auto it = std::find_if(previous.begin(),previous.end(),[&](const auto& p) { return path_equal(p.path,*path); });
        if (it != previous.end() && (!contains_photo(visible_,*path) || (!shows_grid() && auto_advance() && status != PhotoSelectionStatus::Pending))) {
            current_.reset();
            for (auto next = it + 1; next != previous.end(); ++next) if (contains_photo(visible_,next->path)) { current_ = next->path; break; }
            if (!current_ && contains_photo(visible_,*path)) current_ = *path;
            if (!current_) while (it != previous.begin()) { --it; if (contains_photo(visible_,it->path)) { current_ = it->path; break; } }
        }
    }
    undo_.push_back({*relative,before,status,from,location()}); if (undo_.size() > 200) undo_.erase(undo_.begin()); redo_.clear(); remember_and_save(); return true;
}
void SelectionSession::restore_location(const Location& value) { record_.filter = value.filter; record_.shows_grid = value.grid; rebuild(); current_ = value.path; if (!current_ || !contains_photo(visible_,*current_)) current_ = visible_.empty() ? std::optional<fs::path>{} : visible_.front().path; }
void SelectionSession::undo() { if (undo_.empty()) return; auto edit = undo_.back(); undo_.pop_back(); redo_.push_back(edit); set_mark(edit.path,edit.before); restore_location(edit.from); remember_and_save(); }
void SelectionSession::redo() { if (redo_.empty()) return; auto edit = redo_.back(); redo_.pop_back(); undo_.push_back(edit); set_mark(edit.path,edit.after); restore_location(edit.to); remember_and_save(); }
void SelectionSession::remember_and_save() { if (current_) record_.last_path = mv::relative_path(root_,*current_); writer_.update(selection_to_json(record_)); }

Json review_to_json(const DuplicateReviewRecord& value) {
    Json decisions = Json::object(); for (const auto& [id,decision] : value.decisions) { Json removals = Json::array(); for (const auto& path : decision.removals) removals.push_back(utf8(path)); decisions[id] = Json{{"Ignored",decision.ignored},{"Removals",removals}}; }
    return Json{{"Version",value.version},{"RootPath",utf8(value.root_path.native())},{"Decisions",decisions},{"GroupId",value.group_id ? Json(*value.group_id) : Json(nullptr)},
        {"Path",value.path ? Json(utf8(*value.path)) : Json(nullptr)},{"Filter",duplicate_filter_names.at(static_cast<std::size_t>(value.filter))}};
}
DuplicateReviewRecord review_from_json(const Json& value, const fs::path& root) {
    try {
        DuplicateReviewRecord result; result.version = static_cast<int>(integer(value.at("Version"),1,1)); result.root_path = wide(value.at("RootPath").get<std::string>());
        if (!path_equal(result.root_path,normalize_root(root)) || !value.at("Decisions").is_object()) throw std::runtime_error("记录不属于此目录");
        for (auto it = value.at("Decisions").begin(); it != value.at("Decisions").end(); ++it) {
            DuplicateDecision decision; decision.ignored = it->value("Ignored",false); const auto& removals = it->at("Removals"); if (!removals.is_array()) throw std::runtime_error("记录勾选无效");
            for (const auto& item : removals) { auto path = wide(item.get<std::string>()); if (!valid_relative(path)) throw std::runtime_error("记录路径无效"); decision.removals.insert(std::move(path)); }
            result.decisions.emplace(it.key(),std::move(decision));
        }
        if (value.contains("GroupId") && !value.at("GroupId").is_null()) result.group_id = value.at("GroupId").get<std::string>();
        result.path = optional_path(value,"Path"); result.filter = enum_value<DuplicateFilter>(value.value("Filter",Json("All")),duplicate_filter_names); return result;
    } catch (const std::exception&) { throw std::runtime_error("重复检查记录无法读取，原记录已保留。"); }
}
std::int64_t parse_datetime_ticks(std::string_view value) {
    // Match the persisted DateTimeOffset format exactly, including seven-digit
    // fractions and UTC offsets; millisecond conversion would change stamp keys.
    auto error = [] { throw std::runtime_error("记录时间格式无效"); };
    if (value.size() < 20 || value[4] != '-' || value[7] != '-' || value[10] != 'T' || value[13] != ':' || value[16] != ':') error();
    auto number = [&](std::size_t start,std::size_t count) { int result = 0; if (start + count > value.size()) error(); for (std::size_t i = start; i < start + count; ++i) { if (value[i] < '0' || value[i] > '9') error(); result = result * 10 + value[i] - '0'; } return result; };
    int y = number(0,4), month = number(5,2), day = number(8,2), hour = number(11,2), minute = number(14,2), second = number(17,2);
    std::chrono::year_month_day date{std::chrono::year(y),std::chrono::month(static_cast<unsigned>(month)),std::chrono::day(static_cast<unsigned>(day))};
    if (y < 1 || y > 9999 || !date.ok() || hour > 23 || minute > 59 || second > 59) error();
    std::size_t at = 19; std::int64_t fraction = 0;
    if (at < value.size() && value[at] == '.') { ++at; int digits = 0; while (at < value.size() && value[at] >= '0' && value[at] <= '9') { if (++digits > 7) error(); fraction = fraction * 10 + value[at++] - '0'; } if (!digits) error(); while (digits++ < 7) fraction *= 10; }
    int offset = 0;
    if (at < value.size() && value[at] == 'Z') { ++at; }
    else if (at < value.size() && (value[at] == '+' || value[at] == '-')) { int sign = value[at++] == '+' ? 1 : -1; if (at + 5 != value.size() || value[at + 2] != ':') error(); int h = number(at,2), m = number(at + 3,2); if (h > 14 || m > 59 || (h == 14 && m)) error(); offset = sign * (h * 60 + m); at += 5; }
    else error();
    if (at != value.size()) error();
    auto days = (std::chrono::sys_days(date) - std::chrono::sys_days(std::chrono::year(1)/1/1)).count();
    std::int64_t ticks = days * 864000000000LL + (hour * 3600LL + minute * 60LL + second - offset * 60LL) * 10000000LL + fraction;
    if (ticks < 0 || ticks > 3155378975999999999LL) error(); return ticks;
}
std::string format_datetime_ticks(std::int64_t ticks) {
    if (ticks < 0 || ticks > 3155378975999999999LL) throw std::runtime_error("记录时间超出范围");
    auto days = ticks / 864000000000LL; auto remaining = ticks % 864000000000LL;
    std::chrono::year_month_day date{std::chrono::sys_days(std::chrono::year(1)/1/1) + std::chrono::days(days)};
    int hour = static_cast<int>(remaining / 36000000000LL); remaining %= 36000000000LL; int minute = static_cast<int>(remaining / 600000000LL); remaining %= 600000000LL; int second = static_cast<int>(remaining / 10000000LL); int fraction = static_cast<int>(remaining % 10000000LL);
    char buffer[48]{}; std::snprintf(buffer,sizeof(buffer),"%04d-%02u-%02uT%02d:%02d:%02d.%07d+00:00",static_cast<int>(date.year()),static_cast<unsigned>(date.month()),static_cast<unsigned>(date.day()),hour,minute,second,fraction); return buffer;
}
Json duplicate_file_to_json(const DuplicateFile& value) {
    Json visual = nullptr;
    if (value.visual) { Json frames = Json::array(); for (const auto& frame : value.visual->frames) frames.push_back(Json{{"Hash",frame.hash},{"Luminance",base64(frame.luminance)},{"Colors",base64(frame.colors)}});
        visual = Json{{"Width",value.visual->width},{"Height",value.visual->height},{"DurationSeconds",value.visual->duration_seconds ? Json(*value.visual->duration_seconds) : Json(nullptr)},{"Frames",frames}}; }
    return Json{{"Path",utf8(value.path)},{"Kind",kind_names.at(static_cast<std::size_t>(value.kind))},
        {"Stamp",Json{{"Length",value.stamp.length},{"ModifiedUtc",format_datetime_ticks(value.stamp.modified_ticks)},{"Identity",value.stamp.identity},{"ChangeTimeUtc",format_datetime_ticks(value.stamp.change_ticks)},{"Key",value.stamp.key()}}},
        {"Digest",value.digest ? Json(*value.digest) : Json(nullptr)},{"Visual",visual}};
}
DuplicateFile duplicate_file_from_json(const Json& value) {
    DuplicateFile result; result.path = wide(value.at("Path").get<std::string>()); if (!valid_relative(result.path)) throw std::runtime_error("缓存路径无效");
    result.kind = enum_value<MediaKind>(value.at("Kind"),kind_names); const auto& stamp = value.at("Stamp");
    result.stamp = {integer(stamp.at("Length")),parse_datetime_ticks(stamp.at("ModifiedUtc").get<std::string>()),stamp.at("Identity").get<std::string>(),parse_datetime_ticks(stamp.at("ChangeTimeUtc").get<std::string>())};
    if (value.contains("Digest") && !value.at("Digest").is_null()) result.digest = value.at("Digest").get<std::string>();
    if (value.contains("Visual") && !value.at("Visual").is_null()) {
        const auto& source = value.at("Visual"); DuplicateVisual visual; visual.width = static_cast<int>(integer(source.at("Width"),1,INT_MAX)); visual.height = static_cast<int>(integer(source.at("Height"),1,INT_MAX));
        if (source.contains("DurationSeconds") && !source.at("DurationSeconds").is_null()) visual.duration_seconds = source.at("DurationSeconds").get<double>();
        if (!source.at("Frames").is_array() || source.at("Frames").size() > 256) throw std::runtime_error("缓存帧数无效");
        for (const auto& item : source.at("Frames")) visual.frames.push_back({unsigned_integer(item.at("Hash")),unbase64<1024>(item.at("Luminance")),unbase64<192>(item.at("Colors"))});
        if (!visual.valid()) throw std::runtime_error("缓存画面无效"); result.visual = std::move(visual);
    }
    return result;
}
} // namespace mv
