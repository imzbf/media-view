#pragma once
#include "mv/media.hpp"
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <limits>
#include <stdexcept>

namespace mv::detail {
using Microsoft::WRL::ComPtr;
struct Failure { MediaError error; };
[[noreturn]] inline void fail(MediaErrorKind kind, HRESULT hr, std::wstring message,
                             std::wstring help = {}, bool retryable = false) {
    throw Failure{{kind, hr, std::move(message), std::move(help), retryable}};
}
inline void cancelled(std::stop_token stop) {
    if (stop.stop_requested()) fail(MediaErrorKind::cancelled, HRESULT_FROM_WIN32(ERROR_CANCELLED), L"操作已取消。");
}
inline void check(HRESULT hr, std::wstring text = L"媒体处理失败。") {
    if (FAILED(hr)) fail(MediaErrorKind::decode_failed, hr, std::move(text));
}
struct Apartment {
    HRESULT result{CoInitializeEx(nullptr, COINIT_MULTITHREADED)};
    Apartment() { if (FAILED(result) && result != RPC_E_CHANGED_MODE) check(result, L"无法初始化媒体线程。"); }
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};
template<class T, class F> MediaResult<T> result(F&& body) {
    try { return {body(), {}}; }
    catch (const Failure& f) { return {T{}, f.error}; }
    catch (const std::bad_alloc&) { return {T{}, MediaError{MediaErrorKind::out_of_memory, E_OUTOFMEMORY, L"内存不足，无法载入此媒体。"}}; }
    catch (const std::filesystem::filesystem_error&) { return {T{}, MediaError{MediaErrorKind::access_denied, E_ACCESSDENIED, L"无法访问文件，文件可能已被移动或访问受限。"}}; }
    catch (const std::exception&) { return {T{}, MediaError{MediaErrorKind::decode_failed, E_FAIL, L"无法载入此媒体。"}}; }
}
inline std::wstring extension(const std::filesystem::path& path) {
    auto s = path.extension().wstring();
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return s;
}
inline std::size_t pixel_bytes(unsigned width, unsigned height) {
    constexpr std::size_t limit = 1024ull * 1024 * 1024;
    const auto size = static_cast<std::uint64_t>(width) * height * 4;
    if (!width || !height || width > 100000 || height > 100000 || size > limit)
        fail(MediaErrorKind::invalid_metadata, E_INVALIDARG, L"媒体尺寸无效或超过可用预览内存。");
    return static_cast<std::size_t>(size);
}
inline std::pair<unsigned, unsigned> fit(unsigned width, unsigned height, unsigned maximum) {
    if (!maximum || std::max(width, height) <= maximum) return {width, height};
    const auto scale = static_cast<double>(maximum) / std::max(width, height);
    return {std::max(1u, static_cast<unsigned>(std::lround(width * scale))),
            std::max(1u, static_cast<unsigned>(std::lround(height * scale)))};
}
void require_file(const std::filesystem::path& path);
std::wstring format_bytes(std::uint64_t size);
std::wstring format_duration(double seconds);
std::wstring file_key(const std::filesystem::path& path, unsigned maximum);
std::shared_ptr<const Frame> orient_frame(const Frame& source, unsigned orientation, std::stop_token stop = {});
MediaError wic_error(HRESULT hr, const std::filesystem::path& path);
} // namespace mv::detail
