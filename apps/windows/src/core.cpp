#include <windows.h>
#include <bcrypt.h>
#include <mv/core.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include "core_unicode_table.hpp"

namespace mv {
namespace {
std::wstring invariant_uppercase(std::wstring_view text,bool ordinal = false) {
    std::wstring result; result.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        std::uint32_t code = text[i];
        if (code >= 0xd800 && code <= 0xdbff && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff)
            code = 0x10000 + ((code - 0xd800) << 10) + (text[++i] - 0xdc00);
        // OrdinalIgnoreCase deliberately leaves LATIN SMALL LETTER LONG S
        // distinct from ASCII S, unlike ToUpperInvariant used by record keys.
        if (!ordinal || code != 0x017f) {
            auto found = std::lower_bound(std::begin(detail::invariant_upper),std::end(detail::invariant_upper),code,[](const auto& pair,auto target) { return pair.first < target; });
            if (found != std::end(detail::invariant_upper) && found->first == code) code = found->second;
        }
        if (code <= 0xffff) result.push_back(static_cast<wchar_t>(code));
        else { code -= 0x10000; result.push_back(static_cast<wchar_t>(0xd800 + (code >> 10))); result.push_back(static_cast<wchar_t>(0xdc00 + (code & 1023))); }
    }
    return result;
}
}
void check_cancelled(std::stop_token stop) { if (stop.stop_requested()) throw Cancelled(); }
std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    if (text.size() > INT_MAX) throw std::length_error("字符串过长");
    int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!length) throw std::runtime_error("路径含无效 Unicode 字符");
    std::string result(length, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr)) throw std::runtime_error("Unicode 编码失败");
    return result;
}
std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    if (text.size() > INT_MAX) throw std::length_error("字符串过长");
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!length) throw std::runtime_error("记录含无效 UTF-8 字符");
    std::wstring result(length, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), length)) throw std::runtime_error("Unicode 解码失败");
    return result;
}
std::string sha256(std::string_view value) {
    BCRYPT_ALG_HANDLE provider = nullptr;
    if (BCryptOpenAlgorithmProvider(&provider, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) throw std::runtime_error("无法初始化 SHA256");
    struct Close { BCRYPT_ALG_HANDLE handle; ~Close() { BCryptCloseAlgorithmProvider(handle, 0); } } close{provider};
    BCRYPT_HASH_HANDLE handle = nullptr;
    if (BCryptCreateHash(provider, &handle, nullptr, 0, nullptr, 0, 0) < 0) throw std::runtime_error("无法创建 SHA256");
    struct Destroy { BCRYPT_HASH_HANDLE handle; ~Destroy() { BCryptDestroyHash(handle); } } destroy{handle};
    while (!value.empty()) {
        auto count = static_cast<ULONG>(std::min<std::size_t>(value.size(), ULONG_MAX));
        if (BCryptHashData(handle, reinterpret_cast<PUCHAR>(const_cast<char*>(value.data())), count, 0) < 0) throw std::runtime_error("SHA256 计算失败");
        value.remove_prefix(count);
    }
    std::array<unsigned char, 32> digest{};
    if (BCryptFinishHash(handle, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) throw std::runtime_error("SHA256 计算失败");
    constexpr char digits[] = "0123456789abcdef";
    std::string result; result.reserve(64);
    for (auto byte : digest) { result.push_back(digits[byte >> 4]); result.push_back(digits[byte & 15]); }
    return result;
}
int ordinal_compare(std::wstring_view a, std::wstring_view b, bool ignore_case) {
    if (!ignore_case || a == b) {
        auto result = a.compare(b); return (result > 0) - (result < 0);
    }
    auto upper_a = invariant_uppercase(a,true), upper_b = invariant_uppercase(b,true);
    auto result = upper_a.compare(upper_b); return (result > 0) - (result < 0);
}
bool path_equal(const fs::path& a, const fs::path& b) { return ordinal_compare(a.native(), b.native(), true) == 0; }
bool PathLess::operator()(const std::wstring& a, const std::wstring& b) const { return ordinal_compare(a, b, true) < 0; }
fs::path normalize_root(const fs::path& path) {
    if (path.empty()) throw std::invalid_argument("路径不能为空");
    auto input = path.native();
    if (input.find(L'\0') != std::wstring::npos) throw std::invalid_argument("路径含空字符");
    DWORD length = GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (!length) throw std::runtime_error("无法解析完整路径");
    std::wstring result(length, L'\0');
    DWORD written = GetFullPathNameW(input.c_str(), length, result.data(), nullptr);
    if (!written || written >= length) throw std::runtime_error("无法解析完整路径");
    result.resize(written);
    std::replace(result.begin(), result.end(), L'/', L'\\');
    auto root_length = fs::path(result).root_path().native().size();
    while (result.size() > root_length && result.back() == L'\\') result.pop_back();
    return fs::path(result);
}
static bool whitespace(wchar_t ch) {
    WORD type = 0;
    return GetStringTypeW(CT_CTYPE1, &ch, 1, &type) && (type & C1_SPACE) != 0;
}
bool valid_relative(std::wstring_view path) {
    if (path.empty() || std::all_of(path.begin(), path.end(), whitespace) || path.front() == L'/' || path.find_first_of(L"\\:") != path.npos || path.find(L'\0') != path.npos) return false;
    std::size_t begin = 0;
    while (begin <= path.size()) {
        auto end = path.find(L'/', begin); if (end == path.npos) end = path.size();
        auto segment = path.substr(begin, end - begin);
        if (segment.empty() || segment == L"." || segment == L"..") return false;
        if (end == path.size()) break;
        begin = end + 1;
    }
    return true;
}
std::optional<std::wstring> relative_path(const fs::path& root, const fs::path& path) {
    auto root_text = normalize_root(root).native();
    auto path_text = normalize_root(path).native();
    if (root_text.back() != L'\\') root_text.push_back(L'\\');
    if (path_text.size() <= root_text.size() || ordinal_compare(std::wstring_view(path_text).substr(0, root_text.size()), root_text, true) != 0) return std::nullopt;
    auto result = path_text.substr(root_text.size()); std::replace(result.begin(), result.end(), L'\\', L'/');
    if (!valid_relative(result)) return std::nullopt;
    return result;
}
fs::path resolve_path(const fs::path& root, std::wstring_view relative) {
    if (!valid_relative(relative)) throw std::runtime_error("记录路径无效，原记录已保留。");
    auto result = normalize_root(root / fs::path(relative));
    if (!relative_path(root, result)) throw std::runtime_error("记录路径超出所选目录。");
    return result;
}
std::string root_key(const fs::path& root) {
    // Persisted keys use .NET invariant casing, not filesystem comparison rules;
    // changing this mapping would make existing directory records unreachable.
    auto text = normalize_root(root).native();
    return sha256(utf8(invariant_uppercase(text)));
}
std::string record_key(std::string_view key) { return sha256(key); }
std::string FileStamp::key() const { return identity + ":" + std::to_string(length) + ":" + std::to_string(modified_ticks) + ":" + std::to_string(change_ticks); }
int natural_compare(std::wstring_view a, std::wstring_view b) {
    std::size_t x = 0, y = 0;
    auto digit = [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; };
    while (x < a.size() && y < b.size()) {
        if (digit(a[x]) && digit(b[y])) {
            auto start_x = x, start_y = y;
            while (x < a.size() && digit(a[x])) ++x;
            while (y < b.size() && digit(b[y])) ++y;
            while (start_x + 1 < x && a[start_x] == L'0') ++start_x;
            while (start_y + 1 < y && b[start_y] == L'0') ++start_y;
            if (x - start_x != y - start_y) return x - start_x < y - start_y ? -1 : 1;
            int result = ordinal_compare(a.substr(start_x, x - start_x), b.substr(start_y, y - start_y));
            if (result) return result;
        } else {
            int result = CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | NORM_IGNORENONSPACE, a.data() + x, 1, b.data() + y, 1, nullptr, nullptr, 0);
            if (result && result != CSTR_EQUAL) return result - CSTR_EQUAL;
            ++x; ++y;
        }
    }
    return (a.size() - x > b.size() - y) - (a.size() - x < b.size() - y);
}
std::vector<MediaEntry> sort_media(std::vector<MediaEntry> entries, LibrarySort order, std::stop_token stop) {
    check_cancelled(stop);
    std::size_t count = 0;
    std::sort(entries.begin(), entries.end(), [&](const MediaEntry& a, const MediaEntry& b) {
        if (++count % 1024 == 0) check_cancelled(stop);
        if ((order == LibrarySort::ModifiedNewest || order == LibrarySort::ModifiedOldest) && a.modified_ticks != b.modified_ticks)
            return order == LibrarySort::ModifiedNewest ? a.modified_ticks > b.modified_ticks : a.modified_ticks < b.modified_ticks;
        int result = natural_compare(a.path.filename().native(), b.path.filename().native());
        if (!result) result = ordinal_compare(a.path.native(), b.path.native());
        return order == LibrarySort::NameDescending ? result > 0 : result < 0;
    });
    check_cancelled(stop); return entries;
}
std::vector<MediaEntry> search_media(std::span<const MediaEntry> entries, std::wstring_view query, std::stop_token stop) {
    while (!query.empty() && whitespace(query.front())) query.remove_prefix(1);
    while (!query.empty() && whitespace(query.back())) query.remove_suffix(1);
    std::vector<MediaEntry> result;
    if (query.empty()) return result;
    for (const auto& entry : entries) {
        check_cancelled(stop);
        auto name = entry.path.filename().native();
        if (FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | NORM_IGNORECASE | NORM_IGNORENONSPACE, name.data(), static_cast<int>(name.size()), query.data(), static_cast<int>(query.size()), nullptr, nullptr, nullptr, 0) >= 0) result.push_back(entry);
    }
    return result;
}
bool RectD::contains(PointD p) const { return p.x >= x && p.x <= x + width && p.y >= y && p.y <= y + height; }
PointD Orientation2D::apply(PointD p) const { return {a * p.x + c * p.y, b * p.x + d * p.y}; }
PointD Orientation2D::inverse(PointD p) const { return {a * p.x + b * p.y, c * p.x + d * p.y}; }
Orientation2D Orientation2D::then(Orientation2D n) const { return {n.a * a + n.c * b, n.b * a + n.d * b, n.a * c + n.c * d, n.b * c + n.d * d}; }
bool CanvasGeometry::has_image() const { return image_size.width > 0 && image_size.height > 0; }
SizeD CanvasGeometry::oriented_image_size() const { return {std::abs(orientation.a) * image_size.width + std::abs(orientation.c) * image_size.height, std::abs(orientation.b) * image_size.width + std::abs(orientation.d) * image_size.height}; }
double CanvasGeometry::fit_scale() const { auto size = oriented_image_size(); return !has_image() || viewport_size.width <= 0 || viewport_size.height <= 0 ? 1 : std::min({viewport_size.width / size.width, viewport_size.height / size.height, 1 / backing_scale}); }
RectD CanvasGeometry::image_frame() const { auto size = oriented_image_size(); return {(viewport_size.width - size.width * scale) / 2 + offset.x, (viewport_size.height - size.height * scale) / 2 + offset.y, size.width * scale, size.height * scale}; }
void CanvasGeometry::set_image(SizeD size, bool reset) { bool changed = image_size != size; image_size = size; if (reset) orientation = {}; if (reset || changed) fit(); }
void CanvasGeometry::resize(SizeD size, double backing) { double previous = backing_scale; viewport_size = size; backing_scale = std::isfinite(backing) ? std::max(1.0, backing) : 1; if (mode == CanvasMode::Fit) { fit(); return; } double ratio = previous / backing_scale; scale = mode == CanvasMode::ActualSize ? 1 / backing_scale : scale * ratio; offset = {offset.x * ratio, offset.y * ratio}; clamp_offset(); }
void CanvasGeometry::fit() { mode = CanvasMode::Fit; scale = fit_scale(); offset = {}; }
void CanvasGeometry::actual_size() { mode = CanvasMode::ActualSize; scale = 1 / backing_scale; offset = {}; }
void CanvasGeometry::zoom(double factor, PointD anchor) {
    if (!has_image() || !std::isfinite(factor) || factor <= 0) return;
    double next = std::clamp(scale * factor, fit_scale() * .1, std::max(32 / backing_scale, fit_scale()));
    double ratio = next / scale;
    offset = {anchor.x - viewport_size.width / 2 - (anchor.x - viewport_size.width / 2 - offset.x) * ratio, anchor.y - viewport_size.height / 2 - (anchor.y - viewport_size.height / 2 - offset.y) * ratio};
    scale = next; mode = CanvasMode::Custom; clamp_offset();
}
void CanvasGeometry::pan(PointD delta) { if (has_image()) { offset.x += delta.x; offset.y += delta.y; clamp_offset(); } }
void CanvasGeometry::rotate(bool clockwise) { set_orientation(orientation.then(clockwise ? Orientation2D{0,1,-1,0} : Orientation2D{0,-1,1,0})); }
void CanvasGeometry::mirror(bool horizontal) { set_orientation(orientation.then({horizontal ? -1 : 1, 0, 0, horizontal ? 1 : -1})); }
void CanvasGeometry::reset_orientation() { set_orientation({}); }
PointD CanvasGeometry::image_point(PointD point) const { auto p = orientation.inverse({(point.x - viewport_size.width / 2 - offset.x) / scale, (point.y - viewport_size.height / 2 - offset.y) / scale}); return {p.x + image_size.width / 2, p.y + image_size.height / 2}; }
void CanvasGeometry::set_orientation(Orientation2D value) { if (!has_image()) return; auto pixel = orientation.inverse({-offset.x / scale, -offset.y / scale}); orientation = value; if (mode == CanvasMode::Fit) fit(); else { auto p = orientation.apply(pixel); offset = {-p.x * scale, -p.y * scale}; clamp_offset(); } }
void CanvasGeometry::clamp_offset() { auto clamp = [](double value, double image, double viewport) { if (image <= viewport) return 0.0; double limit = (image + viewport) / 2 - std::min(32.0, viewport / 2); return std::clamp(value, -limit, limit); }; auto size = oriented_image_size(); offset = {clamp(offset.x, size.width * scale, viewport_size.width), clamp(offset.y, size.height * scale, viewport_size.height)}; }
} // namespace mv
