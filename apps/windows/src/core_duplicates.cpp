#include <mv/core.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <mutex>
#include <numeric>
#include <thread>
#include <unordered_map>

namespace mv {
DuplicateFrame duplicate_frame_from_bgra(std::span<const std::uint8_t> pixels, int stride) {
    if (stride < 128 || pixels.size() < static_cast<std::size_t>(31LL * stride + 128)) throw std::invalid_argument("需要 32×32 BGRA 图像。");
    std::array<std::uint8_t,4096> normalized{};
    for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) {
        auto input = y * static_cast<std::size_t>(stride) + x * 4; auto output = (y * 32 + x) * 4; auto alpha = pixels[input + 3];
        for (int c = 0; c < 3; ++c) normalized[output + c] = static_cast<std::uint8_t>((pixels[input + c] * alpha + 127) / 255);
        normalized[output + 3] = alpha;
    }
    DuplicateFrame result;
    for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) { int i = (y * 32 + x) * 4; result.luminance[y * 32 + x] = static_cast<std::uint8_t>(std::round(normalized[i + 2] * .299 + normalized[i + 1] * .587 + normalized[i] * .114)); }
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) for (int channel = 0; channel < 3; ++channel) {
        int sum = 0; for (int dy = 0; dy < 4; ++dy) for (int dx = 0; dx < 4; ++dx) sum += normalized[((y * 4 + dy) * 32 + x * 4 + dx) * 4 + 2 - channel];
        result.colors[(y * 8 + x) * 3 + channel] = static_cast<std::uint8_t>(sum / 16);
    }
    static const auto cosines = [] { std::array<std::array<double,32>,8> value{}; for (int u = 0; u < 8; ++u) for (int x = 0; x < 32; ++x) value[u][x] = std::cos((2 * x + 1) * u * std::acos(-1.0) / 64); return value; }();
    std::array<std::array<double,8>,32> rows{};
    for (int y = 0; y < 32; ++y) for (int u = 0; u < 8; ++u) for (int x = 0; x < 32; ++x) rows[y][u] += result.luminance[y * 32 + x] * cosines[u][x];
    std::array<double,64> coefficients{};
    for (int v = 0; v < 8; ++v) for (int u = 0; u < 8; ++u) { for (int y = 0; y < 32; ++y) coefficients[v * 8 + u] += rows[y][u] * cosines[v][y]; if (std::abs(coefficients[v * 8 + u]) < .000001) coefficients[v * 8 + u] = 0; }
    auto sorted = coefficients; std::sort(sorted.begin() + 1,sorted.end()); double median = sorted[32];
    for (int i = 1; i < 64; ++i) if (coefficients[i] > median) result.hash |= 1ULL << i;
    return result;
}
bool DuplicateFrame::matches(const DuplicateFrame& other, bool video) const {
    if (std::popcount(hash ^ other.hash) > (video ? 8 : 6)) return false;
    int color = 0; for (std::size_t i = 0; i < colors.size(); ++i) color += std::abs(static_cast<int>(colors[i]) - other.colors[i]);
    if (color / (192.0 * 255) > .055) return false;
    double total = 0;
    for (int row = 0; row < 4; ++row) for (int column = 0; column < 4; ++column) {
        double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
        for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) { int i = (row * 8 + y) * 32 + column * 8 + x; double a = luminance[i], b = other.luminance[i]; sx += a; sy += b; sxx += a * a; syy += b * b; sxy += a * b; }
        double mx = sx / 64, my = sy / 64, vx = std::max(0.0,sxx / 64 - mx * mx), vy = std::max(0.0,syy / 64 - my * my);
        double score = ((2 * mx * my + 6.5025) * (2 * (sxy / 64 - mx * my) + 58.5225)) / ((mx * mx + my * my + 6.5025) * (vx + vy + 58.5225));
        if (score < (video ? .75 : .85)) return false; total += score;
    }
    return total / 16 >= (video ? .95 : .97);
}
bool DuplicateVisual::valid() const { return width > 0 && height > 0 && (!duration_seconds || (std::isfinite(*duration_seconds) && *duration_seconds > 0)); }
std::optional<std::uint64_t> DuplicateVisual::index_hash() const { return frames.empty() ? std::nullopt : std::optional(frames[frames.size() / 2].hash); }
bool DuplicateVisual::matches(const DuplicateVisual& other) const {
    if (!valid() || !other.valid() || frames.empty() || frames.size() != other.frames.size()) return false;
    if (std::abs((static_cast<double>(width) / height) / (static_cast<double>(other.width) / other.height) - 1) > .02) return false;
    if (duration_seconds && other.duration_seconds) { if (std::abs(*duration_seconds - *other.duration_seconds) > std::max(.25,std::min(*duration_seconds,*other.duration_seconds) * .005)) return false; }
    else if (duration_seconds.has_value() != other.duration_seconds.has_value()) return false;
    for (std::size_t i = 0; i < frames.size(); ++i) if (!frames[i].matches(other.frames[i],duration_seconds.has_value())) return false;
    return true;
}
std::wstring DuplicateFile::identity() const { auto result = path; result.push_back(L'\0'); result += wide(stamp.key()); return result; }
DuplicateGroup make_duplicate_group(std::vector<DuplicateFile> files, DuplicateMatch match) {
    std::sort(files.begin(),files.end(),[](const auto& a,const auto& b) {
        auto area_a = a.visual ? static_cast<std::int64_t>(a.visual->width) * a.visual->height : 0;
        auto area_b = b.visual ? static_cast<std::int64_t>(b.visual->width) * b.visual->height : 0;
        if (area_a != area_b) return area_a > area_b;
        if (a.stamp.length != b.stamp.length) return a.stamp.length > b.stamp.length;
        return natural_compare(a.path,b.path) < 0;
    });
    // Keep the v1 identity byte layout independent of display order. A changed
    // file stamp must produce a new group ID and must not inherit delete choices.
    std::vector<std::wstring> identities; for (const auto& file : files) identities.push_back(file.identity());
    std::sort(identities.begin(),identities.end(),[](const auto& a,const auto& b) { return ordinal_compare(a,b) < 0; });
    std::string source = match == DuplicateMatch::Exact ? "v1:exact\n" : "v1:similar\n";
    for (std::size_t i = 0; i < identities.size(); ++i) { if (i) source += '\n'; source += utf8(identities[i]); }
    return {sha256(source),match,std::move(files)};
}
namespace {
using Units = std::vector<std::vector<std::size_t>>;
Units make_units(std::span<const DuplicateFile> files) {
    std::map<std::string,std::vector<std::size_t>> by_key;
    for (std::size_t i = 0; i < files.size(); ++i) { const auto& file = files[i]; auto key = file.digest ? std::to_string(static_cast<int>(file.kind)) + ":" + std::to_string(file.stamp.length) + ":" + *file.digest : "path:" + utf8(file.path); by_key[key].push_back(i); }
    Units units; for (auto& [key,indices] : by_key) units.push_back(std::move(indices));
    std::sort(units.begin(),units.end(),[&](const auto& a,const auto& b) { return ordinal_compare(files[a.front()].path,files[b.front()].path) < 0; }); return units;
}
class HashIndex {
    struct Node { std::uint64_t hash; std::vector<std::size_t> values; std::map<int,std::unique_ptr<Node>> children; };
    std::unique_ptr<Node> root_;
public:
    void insert(std::uint64_t hash,std::size_t value) {
        if (!root_) { root_ = std::make_unique<Node>(Node{hash,{value},{}}); return; }
        auto* node = root_.get();
        for (;;) { int distance = std::popcount(node->hash ^ hash); if (!distance) { node->values.push_back(value); return; } auto& child = node->children[distance]; if (!child) { child = std::make_unique<Node>(Node{hash,{value},{}}); return; } node = child.get(); }
    }
    std::vector<std::size_t> matches(std::uint64_t hash,int radius) const {
        std::vector<std::size_t> result; if (!root_) return result; std::vector<const Node*> nodes{root_.get()};
        while (!nodes.empty()) { auto* node = nodes.back(); nodes.pop_back(); int distance = std::popcount(node->hash ^ hash); if (distance <= radius) result.insert(result.end(),node->values.begin(),node->values.end()); for (const auto& [edge,child] : node->children) if (std::abs(edge - distance) <= radius) nodes.push_back(child.get()); }
        std::sort(result.begin(),result.end()); return result;
    }
};
std::vector<DuplicateGroup> group_units(std::span<const DuplicateFile> files,const Units& units,std::stop_token stop) {
    std::vector<std::vector<std::size_t>> collections; std::map<MediaKind,HashIndex> trees;
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        check_cancelled(stop); const auto& file = files[units[unit][0]]; bool joined = false;
        if (file.visual && file.visual->index_hash()) {
            auto hash = *file.visual->index_hash(); auto& tree = trees[file.kind];
            for (auto candidate : tree.matches(hash,file.kind == MediaKind::Image ? 6 : 8)) {
                check_cancelled(stop);
                // Similarity is not transitive: require a match with every unit
                // so an A~B~C chain cannot place dissimilar A and C in one group.
                bool compatible = std::all_of(collections[candidate].begin(),collections[candidate].end(),[&](auto other) { const auto& visual = files[units[other][0]].visual; return visual && file.visual->matches(*visual); });
                if (compatible) { collections[candidate].push_back(unit); joined = true; break; }
            }
            if (!joined) tree.insert(hash,collections.size());
        }
        if (!joined) collections.push_back({unit});
    }
    std::vector<DuplicateGroup> result;
    for (const auto& collection : collections) { std::vector<DuplicateFile> group; for (auto unit : collection) for (auto index : units[unit]) group.push_back(files[index]); if (group.size() > 1) result.push_back(make_duplicate_group(std::move(group),collection.size() == 1 ? DuplicateMatch::Exact : DuplicateMatch::Similar)); }
    std::sort(result.begin(),result.end(),[](const auto& a,const auto& b) { if (a.match != b.match) return a.match < b.match; auto minimum = [](const auto& group) { return std::min_element(group.files.begin(),group.files.end(),[](const auto& x,const auto& y) { return ordinal_compare(x.path,y.path) < 0; })->path; }; return ordinal_compare(minimum(a),minimum(b)) < 0; });
    return result;
}
template<class Callback> void two_workers(std::size_t count,Callback callback,std::stop_token stop) {
    std::atomic<std::size_t> next{0}; std::atomic<bool> failed{false}; std::mutex mutex; std::exception_ptr failure;
    auto worker = [&] { try { for (;;) { check_cancelled(stop); if (failed.load()) return; auto index = next.fetch_add(1); if (index >= count) return; callback(index); } } catch (...) { std::lock_guard lock(mutex); if (!failure) failure = std::current_exception(); failed = true; } };
    if (!count) return; std::thread first(worker); worker(); first.join(); if (failure) std::rethrow_exception(failure);
}
std::map<std::wstring,DuplicateFile,PathLess> read_cache(const fs::path& root,const RecordCallbacks& records,std::string_view key,bool legacy) {
    std::map<std::wstring,DuplicateFile,PathLess> cache; if (!records.load) return cache;
    try {
        auto value = records.load("DuplicateChecks",key); if (!value || !value->is_object() || !value->contains("Files") || !value->at("Files").is_object()) return cache;
        if (!path_equal(wide(value->at("RootPath").get<std::string>()),root) || value->at("Version") != (legacy ? 1 : 2)) return cache;
        if (!legacy && value->value("DecoderRevision",std::string{}) != visual_cache_revision) return cache;
        for (auto it = value->at("Files").begin(); it != value->at("Files").end(); ++it) try {
            // Old full-file digests remain reusable after a stamp check. Visual
            // fingerprints depend on decoder/color/resize behavior and do not.
            Json item = it.value(); if (legacy) item["Visual"] = nullptr;
            auto file = duplicate_file_from_json(item); if (ordinal_compare(wide(it.key()),file.path,true)) continue;
            if (file.digest && (file.digest->size() != 64 || file.digest->find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)) file.digest.reset();
            cache.emplace(file.path,std::move(file));
        } catch (const std::exception&) { }
    } catch (const std::exception&) { }
    return cache;
}
DuplicateReviewRecord load_review(const fs::path& root,const RecordCallbacks& records,const std::optional<DuplicateReviewRecord>& restored) {
    if (restored) return review_from_json(review_to_json(*restored),root);
    if (records.load) if (auto value = records.load("DuplicateChecks",root_key(root) + "-review")) return review_from_json(*value,root);
    DuplicateReviewRecord value; value.root_path = root; return value;
}
bool decision_valid(const DuplicateGroup& group,const DuplicateDecision& decision) {
    if (decision.removals.size() >= group.files.size()) return false;
    for (const auto& path : decision.removals) if (std::none_of(group.files.begin(),group.files.end(),[&](const auto& file) { return ordinal_compare(path,file.path,true) == 0; })) return false;
    return true;
}
} // namespace
std::vector<DuplicateGroup> group_duplicates(std::span<const DuplicateFile> files,std::stop_token stop) { return group_units(files,make_units(files),stop); }
DuplicateScanResult scan_duplicates(const fs::path& input_root,const DuplicateCallbacks& files,const RecordCallbacks& records,std::function<void(const DuplicateProgress&)> progress,std::stop_token stop) {
    auto root = normalize_root(input_root); auto key = root_key(root); std::string cache_key = key + "-cache-" + std::string(visual_cache_revision);
    if (!files.catalog || !files.read_stamp || !files.hash_file || !files.analyze) throw std::invalid_argument("重复检查服务不完整");
    auto report = [&](std::string phase,int completed = 0,int total = 0) { if (progress) progress({std::move(phase),completed,total}); };
    report("正在整理文件…"); auto entries = files.catalog(root,stop); auto cache = read_cache(root,records,cache_key,false); auto legacy = read_cache(root,records,key + "-cache",true);
    std::map<std::wstring,MediaEntry,PathLess> by_path; std::vector<DuplicateFile> data; std::vector<DuplicateIssue> issues;
    if (files.skipped_paths) if (auto skipped = files.skipped_paths()) issues.push_back({root,"有 " + std::to_string(skipped) + " 条路径无法读取，未纳入检查。"});
    for (auto& entry : entries) {
        check_cancelled(stop); auto relative = mv::relative_path(root,entry.path); if (!relative || by_path.contains(*relative)) continue;
        try { auto stamp = files.read_stamp(entry.path); DuplicateFile file{*relative,entry.kind,stamp,{},{}};
            auto found = cache.find(*relative); if (found != cache.end() && found->second.stamp == stamp && found->second.kind == entry.kind) file = found->second;
            else { auto old = legacy.find(*relative); if (old != legacy.end() && old->second.stamp == stamp && old->second.kind == entry.kind) file.digest = old->second.digest; }
            data.push_back(std::move(file)); by_path.emplace(*relative,std::move(entry));
        } catch (const Cancelled&) { throw; } catch (const std::exception& e) { issues.push_back({fs::path(*relative),e.what()}); }
    }
    std::map<std::pair<MediaKind,std::int64_t>,std::vector<std::size_t>> lengths; for (std::size_t i = 0; i < data.size(); ++i) lengths[{data[i].kind,data[i].stamp.length}].push_back(i);
    std::vector<std::size_t> pending_hash; for (const auto& [length,indices] : lengths) if (indices.size() > 1) for (auto index : indices) if (!data[index].digest) pending_hash.push_back(index);
    std::sort(pending_hash.begin(),pending_hash.end()); std::mutex mutex; std::atomic<int> checked{0};
    auto verify = [&](const DuplicateFile& file) { check_cancelled(stop); if (files.read_stamp(resolve_path(root,file.path)) != file.stamp) throw std::runtime_error("文件已变化，请重新检查。"); };
    report("核对完整文件",0,static_cast<int>(pending_hash.size()));
    two_workers(pending_hash.size(),[&](std::size_t index) {
        auto& file = data[pending_hash[index]];
        try { verify(file); auto digest = files.hash_file(resolve_path(root,file.path),stop); verify(file); file.digest = std::move(digest); }
        catch (const Cancelled&) { throw; } catch (const std::exception& e) { std::lock_guard lock(mutex); issues.push_back({fs::path(file.path),e.what()}); }
        auto done = ++checked; std::lock_guard lock(mutex); report("核对完整文件",done,static_cast<int>(pending_hash.size()));
    },stop);
    auto units = make_units(data); std::vector<std::size_t> pending;
    for (std::size_t unit = 0; unit < units.size(); ++unit) { std::optional<DuplicateVisual> visual; for (auto index : units[unit]) if (data[index].visual) { visual = data[index].visual; break; } if (visual) for (auto index : units[unit]) data[index].visual = visual; else pending.push_back(unit); }
    checked = 0; report("比较照片和视频画面",0,static_cast<int>(pending.size()));
    two_workers(pending.size(),[&](std::size_t index) {
        auto unit = pending[index]; auto& file = data[units[unit][0]];
        try { verify(file); auto visual = files.analyze(by_path.at(file.path),stop); verify(file); if (!visual.valid()) throw std::runtime_error("无法分析文件画面。"); for (auto member : units[unit]) data[member].visual = visual; }
        catch (const Cancelled&) { throw; } catch (const std::exception& e) { std::lock_guard lock(mutex); issues.push_back({fs::path(file.path),e.what()}); }
        auto done = ++checked; std::lock_guard lock(mutex); report("比较照片和视频画面",done,static_cast<int>(pending.size()));
    },stop);
    check_cancelled(stop); report("整理重复组…",0,static_cast<int>(units.size())); auto groups = group_units(data,units,stop); check_cancelled(stop);
    // Publish the cache only after both worker phases and grouping complete;
    // cancellation during analysis must not replace it with partial results.
    if (records.save) try { Json entries_json = Json::object(); for (const auto& file : data) entries_json[utf8(file.path)] = duplicate_file_to_json(file);
        records.save("DuplicateChecks",cache_key,Json{{"Version",2},{"RootPath",utf8(root.native())},{"DecoderRevision",visual_cache_revision},{"Files",entries_json}});
    } catch (const Cancelled&) { throw; } catch (const std::exception& e) { issues.push_back({fs::path(L"指纹缓存"),std::string("本次结果可用，下次需要重新分析：") + e.what()}); }
    check_cancelled(stop); return {std::move(groups),std::move(issues),static_cast<int>(data.size())};
}
DuplicateCleanupResult clean_duplicates(const fs::path& root,std::span<const DuplicateGroup> groups,const std::set<std::wstring,PathLess>& removals,const DuplicateCallbacks& files,std::function<void(const DuplicateProgress&)> progress,std::stop_token stop) {
    if (!files.read_stamp || !files.trash) throw std::invalid_argument("清理服务不完整");
    DuplicateCleanupResult result; int total = 0, completed = 0; for (const auto& group : groups) for (const auto& file : group.files) if (removals.contains(file.path)) ++total;
    auto report = [&] { if (progress) progress({"正在移到回收站",completed,total}); };
    auto verify = [&](const DuplicateFile& file) { check_cancelled(stop); if (files.read_stamp(resolve_path(root,file.path)) != file.stamp) throw std::runtime_error("文件已变化或不是普通文件，请重新检查后再清理。"); };
    for (const auto& group : groups) {
        std::vector<const DuplicateFile*> selected, keepers; for (const auto& file : group.files) (removals.contains(file.path) ? selected : keepers).push_back(&file);
        if (selected.empty()) continue;
        try { check_cancelled(stop); if (keepers.empty()) throw std::runtime_error("每组至少需要保留一个仍然有效的文件。"); for (const auto& file : group.files) verify(file); }
        catch (const Cancelled&) { result.cancelled = true; break; }
        catch (const std::exception& e) { for (auto file : selected) result.issues.push_back({fs::path(file->path),e.what()}); completed += static_cast<int>(selected.size()); report(); continue; }
        for (auto file : selected) {
            // Recheck a keeper before each deletion: another process may remove
            // or replace the retained copy after the initial whole-group check.
            try { verify(*file); bool valid_keeper = false; for (auto keeper : keepers) try { verify(*keeper); valid_keeper = true; break; } catch (const Cancelled&) { throw; } catch (...) { }
                if (!valid_keeper) throw std::runtime_error("保留件已变化或缺失，已停止该文件的清理。");
                files.trash(resolve_path(root,file->path),file->stamp); result.removed.insert(file->path);
            } catch (const Cancelled&) { result.cancelled = true; break; }
            catch (const std::exception& e) { result.issues.push_back({fs::path(file->path),e.what()}); }
            ++completed; report();
        }
        if (result.cancelled) break;
    }
    return result;
}
DuplicateSession::DuplicateSession(fs::path root,RecordCallbacks records,std::optional<DuplicateReviewRecord> restored)
    : root_(normalize_root(root)),record_(load_review(root_,records,restored)),writer_([records,key = root_key(root_) + "-review"](const Json& value) { if (records.save) records.save("DuplicateChecks",key,value); }) {}
std::vector<const DuplicateGroup*> DuplicateSession::visible_groups() const {
    std::vector<const DuplicateGroup*> result;
    for (const auto& group : groups_) { auto it = record_.decisions.find(group.id); bool ignored = it != record_.decisions.end() && it->second.ignored;
        bool visible = filter() == DuplicateFilter::Ignored ? ignored : !ignored && (filter() == DuplicateFilter::All || (filter() == DuplicateFilter::Exact && group.match == DuplicateMatch::Exact) || (filter() == DuplicateFilter::Similar && group.match == DuplicateMatch::Similar));
        if (visible) result.push_back(&group);
    } return result;
}
std::vector<DuplicateFile> DuplicateSession::pending_files() const {
    std::vector<DuplicateFile> result;
    if (!completed_) return result;
    for (const auto& group : groups_) { auto it = record_.decisions.find(group.id); if (it == record_.decisions.end() || it->second.ignored || !decision_valid(group,it->second)) continue; for (const auto& file : group.files) if (it->second.removals.contains(file.path)) result.push_back(file); } return result;
}
const DuplicateGroup* DuplicateSession::selected_group() const { if (record_.group_id) for (const auto& group : groups_) if (group.id == *record_.group_id) return &group; return nullptr; }
const DuplicateFile* DuplicateSession::selected_file() const { auto* group = selected_group(); if (group && record_.path) for (const auto& file : group->files) if (!ordinal_compare(file.path,*record_.path,true)) return &file; return nullptr; }
void DuplicateSession::apply_scan_result(DuplicateScanResult result) { groups_ = std::move(result.groups); issues_ = std::move(result.issues); file_count_ = result.file_count; completed_ = true; busy_ = false; reconcile(); }
void DuplicateSession::apply_cleanup_result(const DuplicateCleanupResult& result) {
    std::vector<DuplicateGroup> next;
    for (const auto& group : groups_) { std::vector<DuplicateFile> kept; for (const auto& file : group.files) if (!result.removed.contains(file.path)) kept.push_back(file); if (kept.size() != group.files.size()) record_.decisions.erase(group.id); if (kept.size() > 1) next.push_back(make_duplicate_group(std::move(kept),group.match)); }
    groups_ = std::move(next); issues_ = result.issues; completed_ = false; busy_ = false; reconcile();
}
void DuplicateSession::reconcile() {
    // Unknown groups remain dormant. Missing codecs must not destroy old decisions.
    for (const auto& group : groups_) { auto it = record_.decisions.find(group.id); if (it != record_.decisions.end() && !decision_valid(group,it->second)) record_.decisions.erase(it); }
    auto visible = visible_groups(); if (!record_.group_id || std::none_of(visible.begin(),visible.end(),[&](auto* group) { return group->id == *record_.group_id; })) record_.group_id = visible.empty() ? std::optional<std::string>{} : visible.front()->id;
    if (!selected_file()) { auto* group = selected_group(); record_.path = group && !group->files.empty() ? std::optional(group->files.front().path) : std::nullopt; } save();
}
void DuplicateSession::select_group(std::string_view id) { if (busy_) return; auto it = std::find_if(groups_.begin(),groups_.end(),[&](const auto& group) { return group.id == id; }); if (it == groups_.end()) return; record_.group_id = it->id; record_.path = it->files.empty() ? std::optional<std::wstring>{} : it->files.front().path; save(); }
void DuplicateSession::select_file(std::wstring_view path) { if (busy_) return; auto* group = selected_group(); if (!group) return; for (const auto& file : group->files) if (!ordinal_compare(file.path,path,true)) { record_.path = file.path; save(); return; } }
void DuplicateSession::set_filter(DuplicateFilter value) { if (busy_ || filter() == value) return; record_.filter = value; auto visible = visible_groups(); record_.group_id = visible.empty() ? std::optional<std::string>{} : visible.front()->id; auto* group = selected_group(); record_.path = group && !group->files.empty() ? std::optional(group->files.front().path) : std::nullopt; save(); }
bool DuplicateSession::is_removal(std::wstring_view path) const { auto* group = selected_group(); if (!group) return false; auto it = record_.decisions.find(group->id); return it != record_.decisions.end() && decision_valid(*group,it->second) && it->second.removals.contains(std::wstring(path)); }
bool DuplicateSession::is_ignored() const { auto* group = selected_group(); if (!group) return false; auto it = record_.decisions.find(group->id); return it != record_.decisions.end() && it->second.ignored; }
bool DuplicateSession::set_removal(std::wstring_view path,bool selected) {
    auto* group = selected_group(); if (!can_review() || !group || is_ignored()) return false;
    auto file = std::find_if(group->files.begin(),group->files.end(),[&](const auto& f) { return !ordinal_compare(f.path,path,true); }); if (file == group->files.end()) return false;
    auto decision = record_.decisions[group->id];
    if (selected) { if (!decision.removals.contains(file->path) && decision.removals.size() + 1 >= group->files.size()) return false; decision.removals.insert(file->path); }
    else decision.removals.erase(file->path);
    record_.decisions[group->id] = std::move(decision); save(); return true;
}
void DuplicateSession::keep_only(std::wstring_view path) { auto* group = selected_group(); if (!can_review() || !group || is_ignored()) return; if (std::none_of(group->files.begin(),group->files.end(),[&](const auto& f) { return !ordinal_compare(f.path,path,true); })) return; DuplicateDecision decision; for (const auto& file : group->files) if (ordinal_compare(file.path,path,true)) decision.removals.insert(file.path); record_.decisions[group->id] = std::move(decision); save(); }
void DuplicateSession::toggle_ignored() { auto* group = selected_group(); if (!can_review() || !group) return; record_.decisions[group->id] = {!is_ignored(),{}}; record_.group_id.reset(); record_.path.reset(); reconcile(); }
void DuplicateSession::save() { writer_.update(review_to_json(record_)); }
} // namespace mv
