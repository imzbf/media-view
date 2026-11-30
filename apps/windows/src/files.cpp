#include <mv/files.hpp>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <sddl.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <iomanip>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

namespace mv {
namespace {
using Microsoft::WRL::ComPtr;
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE h = INVALID_HANDLE_VALUE) : value(h) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, INVALID_HANDLE_VALUE)) {}
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
};
[[noreturn]] void fail(const wchar_t* operation, DWORD code = GetLastError()) {
    wchar_t* detail = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&detail), 0, nullptr);
    std::wstring text(operation);
    if (detail) { text += L"："; text += detail; LocalFree(detail); }
    else text += L"（" + std::to_wstring(code) + L"）";
    throw std::runtime_error(utf8(text));
}
void hrcheck(HRESULT hr, const wchar_t* operation) { if (FAILED(hr)) fail(operation, static_cast<DWORD>(hr)); }
void no_links(const fs::path& path) {
    auto absolute = fs::absolute(path).lexically_normal();
    for (auto current = absolute; !current.empty();) {
        auto attributes = GetFileAttributesW(current.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("路径包含链接或联接，操作已停止。");
        auto parent = current.parent_path();
        if (parent == current) break;
        current = std::move(parent);
    }
}
Handle open_regular(const fs::path& path, bool lock_changes) {
    no_links(path);
    // Hashing and export keep this handle open without write/delete sharing,
    // preventing source edits or replacement while its bytes are being read.
    Handle file(CreateFileW(path.c_str(), GENERIC_READ,
        lock_changes ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) fail(L"无法读取原文件");
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (!GetFileInformationByHandleEx(file.value, FileAttributeTagInfo, &attributes, sizeof attributes)) fail(L"无法核对原文件");
    if (attributes.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
        throw std::runtime_error("原文件已改变，不能操作目录或链接。");
    return file;
}
FileStamp stamp(HANDLE file) {
    FILE_BASIC_INFO basic{}; FILE_STANDARD_INFO standard{}; FILE_ID_INFO id{};
    if (!GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof basic) ||
        !GetFileInformationByHandleEx(file, FileStandardInfo, &standard, sizeof standard) ||
        !GetFileInformationByHandleEx(file, FileIdInfo, &id, sizeof id)) fail(L"无法读取文件身份");
    uint64_t low{}, high{};
    std::memcpy(&low, id.FileId.Identifier, 8); std::memcpy(&high, id.FileId.Identifier + 8, 8);
    std::ostringstream identity;
    identity << std::hex << std::setfill('0') << std::setw(16) << id.VolumeSerialNumber << ':'
        << std::setw(16) << high << std::setw(16) << low;
    constexpr int64_t epoch_ticks = 504911232000000000LL;
    return {standard.EndOfFile.QuadPart, basic.LastWriteTime.QuadPart + epoch_ticks,
        identity.str(), basic.ChangeTime.QuadPart + epoch_ticks};
}
std::wstring unique_token() {
    GUID guid{}; hrcheck(CoCreateGuid(&guid), L"无法创建唯一名称");
    wchar_t text[40]{}; StringFromGUID2(guid, text, 40); return text;
}
bool skip_path(const fs::path& path, DWORD attributes) {
    auto name = path.filename().wstring();
    return (attributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        (!name.empty() && name.front() == L'.') || ordinal_compare(path.extension().wstring(), L".app", true) == 0;
}
void write_all(HANDLE file, std::string_view bytes) {
    while (!bytes.empty()) {
        DWORD written = 0;
        const auto chunk = static_cast<DWORD>(std::min<size_t>(bytes.size(), 1024 * 1024));
        if (!WriteFile(file, bytes.data(), chunk, &written, nullptr) || written == 0) fail(L"写入失败");
        bytes.remove_prefix(written);
    }
}
std::optional<Json> read_json(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return std::nullopt;
        fail(L"无法读取记录", error);
    }
    auto file = open_regular(path, true);
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.value, &length)) fail(L"无法读取记录长度");
    if (length.QuadPart < 1 || length.QuadPart > 64LL * 1024 * 1024) throw std::runtime_error("记录大小无效，原记录已保留。");
    std::string bytes(static_cast<size_t>(length.QuadPart), '\0');
    size_t position = 0;
    while (position < bytes.size()) {
        DWORD read = 0;
        if (!ReadFile(file.value, bytes.data() + position, static_cast<DWORD>(std::min<size_t>(bytes.size() - position, 1024 * 1024)), &read, nullptr) || !read)
            throw std::runtime_error("记录读取不完整，原记录已保留。");
        position += read;
    }
    try { return Json::parse(bytes); }
    catch (...) { throw std::runtime_error("保存的记录无效，原记录已保留。"); }
}
void atomic_json(const fs::path& path, const Json& json) {
    no_links(path);
    fs::create_directories(path.parent_path());
    no_links(path);
    // Use a sibling temporary so the complete, flushed JSON can replace the
    // existing record without exposing a truncated record to readers.
    auto temporary = path; temporary += L"." + unique_token() + L".tmp";
    try {
        {
            Handle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!file) fail(L"无法保存记录");
            write_all(file.value, json.dump(2));
            if (!FlushFileBuffers(file.value)) fail(L"无法完成记录保存");
        }
        no_links(path);
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (!ReplaceFileW(path.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr)) fail(L"无法替换记录，原记录已保留");
        } else if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) fail(L"无法提交记录");
    } catch (...) { DeleteFileW(temporary.c_str()); throw; }
}

class RecycleSink final : public IFileOperationProgressSink {
    std::atomic<ULONG> references_{1};
    fs::path path_;
    FileStamp expected_;
    std::stop_token stop_;
public:
    bool recycled = false;
    RecycleSink(fs::path path, FileStamp expected, std::stop_token stop) : path_(std::move(path)), expected_(std::move(expected)), stop_(stop) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
        if (!value) return E_POINTER; *value = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IFileOperationProgressSink)) { *value = this; AddRef(); return S_OK; }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override { auto result = --references_; if (!result) delete this; return result; }
    HRESULT STDMETHODCALLTYPE StartOperations() override { return stop_.stop_requested() ? E_ABORT : S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags, IShellItem*) override {
        if (stop_.stop_requested() || !(flags & 0x80)) return E_ABORT; // TSF_DELETE_RECYCLE_IF_POSSIBLE.
        try { return readStamp(path_) == expected_ ? S_OK : E_ABORT; } catch (...) { return E_ABORT; }
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem*, HRESULT result, IShellItem* created) override {
        // A success HRESULT alone is insufficient: require the shell to report
        // the destination item in the Recycle Bin before acknowledging removal.
        recycled = SUCCEEDED(result) && created != nullptr;
        return recycled ? S_OK : FAILED(result) ? result : E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return stop_.stop_requested() ? E_ABORT : S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
};
}

std::wstring fileErrorText(const std::exception& error) { try { return wide(error.what()); } catch (...) { return L"文件操作失败，请检查权限并重试。"; } }
FileStamp readStamp(const fs::path& path) { auto file = open_regular(fs::absolute(path), false); return stamp(file.value); }
std::optional<MediaKind> kindForPath(const fs::path& path) {
    auto extension = path.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c; });
    if (extension == L".mp4" || extension == L".mov" || extension == L".m4v") return MediaKind::Video;
    static const std::set<std::wstring> images { L".jpg",L".jpeg",L".jpe",L".png",L".heic",L".heif",L".gif",L".tif",L".tiff",L".webp",L".bmp",L".dib",L".ico",
        L".dng",L".cr2",L".cr3",L".crw",L".nef",L".nrw",L".arw",L".srf",L".sr2",L".raf",L".rw2",L".orf",L".ori",L".pef",L".ptx",L".rwl",L".raw",L".3fr",L".fff",L".iiq",L".kdc",L".dcr",L".mos",L".mrw",L".erf",L".srw",L".x3f" };
    if (images.contains(extension)) return MediaKind::Image;
    return std::nullopt;
}
CatalogSnapshot scanCatalog(const std::vector<fs::path>& inputs, bool recursive, std::stop_token stop,
    const std::function<void(const CatalogSnapshot&)>& progress) {
    CatalogSnapshot result;
    for (const auto& input : inputs) {
        check_cancelled(stop);
        try {
            auto path = normalize_root(input); no_links(path);
            auto attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || skip_path(path, attributes)) continue;
            if (attributes & FILE_ATTRIBUTE_DIRECTORY) result.root = path;
            else if (kindForPath(path)) { auto valid = open_regular(path, false); result.root = path.parent_path(); result.preferred = path; }
            else continue;
            WIN32_FIND_DATAW data{};
            HANDLE search = FindFirstFileW((result.root / L"*").c_str(), &data);
            if (search == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_NOT_FOUND) { result.root.clear(); result.preferred.reset(); continue; }
            if (search != INVALID_HANDLE_VALUE) FindClose(search);
            break;
        } catch (const Cancelled&) { throw; } catch (...) { result.root.clear(); result.preferred.reset(); }
    }
    if (result.root.empty()) throw std::runtime_error("无法打开这些项目。请选择可读取的图片、视频或文件夹。");
    std::set<std::wstring, PathLess> seen;
    auto add = [&](const fs::path& path) {
        auto kind = kindForPath(path); if (!kind || seen.contains(path.wstring())) return;
        auto s = readStamp(path); auto relative = relative_path(result.root, path); if (!relative) return;
        result.entries.push_back({path, *kind, *relative, s.length, s.modified_ticks}); seen.insert(path.wstring());
    };
    if (result.preferred) add(*result.preferred);
    if (progress) progress(result);
    std::vector<fs::path> directories{result.root};
    auto last = std::chrono::steady_clock::now();
    while (!directories.empty()) {
        check_cancelled(stop);
        auto directory = std::move(directories.back()); directories.pop_back();
        no_links(directory);
        WIN32_FIND_DATAW data{};
        auto finder = FindFirstFileW((directory / L"*").c_str(), &data);
        if (finder == INVALID_HANDLE_VALUE) {
            auto code = GetLastError(); if (code == ERROR_FILE_NOT_FOUND) continue;
            if (path_equal(directory, result.root)) fail(L"无法读取文件夹", code);
            ++result.skipped; continue;
        }
        try {
            do {
                check_cancelled(stop);
                auto path = directory / data.cFileName;
                if (skip_path(path, data.dwFileAttributes)) continue;
                if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (recursive) directories.push_back(path); }
                else try { add(path); } catch (const Cancelled&) { throw; } catch (...) { ++result.skipped; }
                auto now = std::chrono::steady_clock::now();
                if (progress && now - last >= std::chrono::milliseconds(200)) { progress(result); last = now; }
            } while (FindNextFileW(finder, &data));
            if (GetLastError() != ERROR_NO_MORE_FILES) ++result.skipped;
        } catch (...) { FindClose(finder); throw; }
        FindClose(finder);
    }
    result.entries = sort_media(std::move(result.entries), LibrarySort::NameAscending, stop);
    result.complete = true; if (progress) progress(result); return result;
}
std::string hashFile(const fs::path& path, std::stop_token stop) {
    check_cancelled(stop); auto file = open_regular(path, true);
    BCRYPT_ALG_HANDLE algorithm{}; BCRYPT_HASH_HANDLE hash{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) throw std::runtime_error("无法初始化 SHA-256。");
    try {
        if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0) throw std::runtime_error("无法创建 SHA-256。");
        std::vector<unsigned char> buffer(1024 * 1024);
        for (;;) {
            check_cancelled(stop); DWORD read{};
            if (!ReadFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) fail(L"读取原文件失败");
            if (!read) break;
            if (BCryptHashData(hash, buffer.data(), read, 0) < 0) throw std::runtime_error("文件校验失败。");
        }
        std::array<unsigned char,32> digest{};
        if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) throw std::runtime_error("无法完成文件校验。");
        BCryptDestroyHash(hash); hash = nullptr; BCryptCloseAlgorithmProvider(algorithm, 0); algorithm = nullptr;
        constexpr char hex[] = "0123456789abcdef"; std::string result; result.reserve(64);
        for (auto byte : digest) { result += hex[byte >> 4]; result += hex[byte & 15]; }
        return result;
    } catch (...) { if (hash) BCryptDestroyHash(hash); if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0); throw; }
}
void trashFile(const fs::path& path, const std::optional<FileStamp>& expected, std::stop_token stop) {
    check_cancelled(stop); auto initial = readStamp(path);
    if (expected && initial != *expected) throw std::runtime_error("文件已变化，请重新检查。");
    std::async(std::launch::async, [path, initial, stop] {
        hrcheck(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), L"无法初始化回收站操作");
        try {
            check_cancelled(stop);
            ComPtr<IFileOperation> operation; hrcheck(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation)), L"无法打开回收站");
            hrcheck(operation->SetOperationFlags(FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE | FOFX_NOCOPYHOOKS | FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI), L"无法配置回收站操作");
            ComPtr<IShellItem> item; hrcheck(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)), L"无法定位原文件");
            ComPtr<RecycleSink> sink; sink.Attach(new RecycleSink(path, initial, stop));
            hrcheck(operation->DeleteItem(item.Get(), sink.Get()), L"无法准备移到回收站");
            hrcheck(operation->PerformOperations(), L"移到回收站失败");
            BOOL aborted{}; hrcheck(operation->GetAnyOperationsAborted(&aborted), L"无法确认回收站结果");
            if (aborted || !sink->recycled || GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
                throw std::runtime_error("无法确认文件已移到回收站，请检查原文件后重试。");
        } catch (...) { CoUninitialize(); throw; }
        CoUninitialize();
    }).get();
}
void copyToClipboard(HWND owner, const fs::path& path) {
    auto valid = open_regular(path, false); auto text = fs::absolute(path).wstring();
    auto bytes = sizeof(DROPFILES) + (text.size() + 2) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GHND, bytes); if (!memory) fail(L"无法分配剪贴板");
    auto block = static_cast<DROPFILES*>(GlobalLock(memory));
    if (!block) { GlobalFree(memory); fail(L"无法准备剪贴板"); }
    block->pFiles = sizeof(DROPFILES); block->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(block) + sizeof(DROPFILES), text.c_str(), (text.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(memory);
    if (!OpenClipboard(owner)) { GlobalFree(memory); fail(L"无法打开剪贴板"); }
    if (!EmptyClipboard() || !SetClipboardData(CF_HDROP, memory)) { CloseClipboard(); GlobalFree(memory); fail(L"无法复制原文件"); }
    HGLOBAL effect = GlobalAlloc(GHND, sizeof(DWORD));
    if (effect) { auto p = static_cast<DWORD*>(GlobalLock(effect)); if (p) { *p = DROPEFFECT_COPY; GlobalUnlock(effect); if (!SetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"), effect)) GlobalFree(effect); } else GlobalFree(effect); }
    CloseClipboard();
}
void reveal(const fs::path& path) {
    PIDLIST_ABSOLUTE item{}; hrcheck(SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr), L"无法定位文件");
    auto result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0); CoTaskMemFree(item); hrcheck(result, L"无法打开资源管理器");
}
fs::path appDataDirectory() {
    const auto count = GetEnvironmentVariableW(L"MEDIAVIEW_DATA_DIR", nullptr, 0);
    if (count > 1) {
        std::wstring override_path(count, L'\0');
        const auto written = GetEnvironmentVariableW(L"MEDIAVIEW_DATA_DIR", override_path.data(), count);
        if (written > 0 && written < count) { override_path.resize(written); return normalize_root(override_path); }
    }
    PWSTR value{}; hrcheck(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &value), L"无法读取用户数据位置");
    fs::path result = fs::path(value) / L"MediaView"; CoTaskMemFree(value); return result;
}
ExportResult exportOriginals(const std::vector<fs::path>& sources, const std::wstring& rootName, const fs::path& destination,
    std::stop_token stop, const std::function<void(size_t,size_t)>& progress) {
    check_cancelled(stop); no_links(destination);
    if (!fs::is_directory(destination)) throw std::runtime_error("导出位置不存在。");
    if (rootName.empty() || rootName.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos || rootName == L"." || rootName == L"..")
        throw std::runtime_error("导出目录名称无效。");
    ExportResult result;
    for (size_t suffix = 1;; ++suffix) {
        check_cancelled(stop);
        result.directory = destination / (rootName + L"－入选照片" + (suffix == 1 ? L"" : L"（" + std::to_wstring(suffix) + L"）"));
        if (CreateDirectoryW(result.directory.c_str(), nullptr)) break;
        auto code = GetLastError(); if (code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) fail(L"无法创建导出目录", code);
    }
    for (size_t index = 0; index < sources.size(); ++index) {
        if (stop.stop_requested()) { result.cancelled = true; break; }
        auto temporary = result.directory / (L".copy-" + unique_token());
        try {
            no_links(result.directory);
            {
                auto source = open_regular(sources[index], true);
                auto before = stamp(source.value);
                Handle output(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH, nullptr));
                if (!output) fail(L"无法创建原图副本");
                std::vector<char> buffer(1024 * 1024);
                for (;;) {
                    check_cancelled(stop); DWORD read{};
                    if (!ReadFile(source.value, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) fail(L"读取原图失败");
                    if (!read) break;
                    write_all(output.value, std::string_view(buffer.data(), read));
                }
                if (stamp(source.value) != before) throw std::runtime_error("原文件在复制期间已变化。");
                if (!FlushFileBuffers(output.value)) fail(L"无法完成原图副本");
            }
            for (size_t suffix = 1;; ++suffix) {
                auto name = suffix == 1 ? sources[index].filename().wstring() : sources[index].stem().wstring() + L"（" + std::to_wstring(suffix) + L"）" + sources[index].extension().wstring();
                auto output = result.directory / name;
                no_links(result.directory);
                if (MoveFileExW(temporary.c_str(), output.c_str(), MOVEFILE_WRITE_THROUGH)) { result.copied.push_back(output); break; }
                auto code = GetLastError(); if (code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) fail(L"提交原图副本失败", code);
            }
        } catch (const Cancelled&) { result.cancelled = true; DeleteFileW(temporary.c_str()); break; }
        catch (const std::exception& error) { result.failures.push_back({sources[index], fileErrorText(error)}); }
        DeleteFileW(temporary.c_str());
        if (progress) progress(index + 1, sources.size());
    }
    return result;
}
RecordStore::RecordStore(fs::path directory) : directory_(directory.empty() ? appDataDirectory() : std::move(directory)) {}
fs::path RecordStore::recordPath(const std::string& category, const std::string& key) const {
    if (category.empty() || !std::all_of(category.begin(), category.end(), [](unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; })) throw std::runtime_error("无效记录分类。");
    return directory_ / wide(category) / (wide(record_key(key)) + L".json");
}
std::optional<Json> RecordStore::load(const std::string& category, const std::string& key) const { std::lock_guard guard(mutex_); return read_json(recordPath(category, key)); }
void RecordStore::save(const std::string& category, const std::string& key, const Json& record) { std::lock_guard guard(mutex_); atomic_json(recordPath(category, key), record); }
std::optional<Json> RecordStore::loadNamed(const std::wstring& filename) const {
    if (filename.empty() || fs::path(filename).filename() != fs::path(filename) || filename.find_first_of(L":/\\") != std::wstring::npos || filename == L"." || filename == L"..") throw std::runtime_error("无效记录名称。");
    std::lock_guard guard(mutex_); return read_json(directory_ / filename);
}
void RecordStore::saveNamed(const std::wstring& filename, const Json& record) {
    if (filename.empty() || fs::path(filename).filename() != fs::path(filename) || filename.find_first_of(L":/\\") != std::wstring::npos || filename == L"." || filename == L"..") throw std::runtime_error("无效记录名称。");
    std::lock_guard guard(mutex_); atomic_json(directory_ / filename, record);
}

struct SingleInstanceBroker::Impl {
    Handle mutex, stop;
    bool primary = false;
    std::wstring pipe_name;
    PSECURITY_DESCRIPTOR security = nullptr;
    std::jthread worker;
    Impl() : stop(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        HANDLE raw_token{}; if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token)) fail(L"无法读取用户身份");
        Handle token(raw_token); DWORD length{}; GetTokenInformation(token.value, TokenUser, nullptr, 0, &length);
        std::vector<unsigned char> buffer(length);
        if (!GetTokenInformation(token.value, TokenUser, buffer.data(), length, &length)) fail(L"无法读取用户身份");
        LPWSTR sid{}; if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid)) fail(L"无法读取用户标识");
        std::wstring identity(sid); LocalFree(sid);
        std::string hash = sha256(utf8(identity)).substr(0,24);
        std::transform(hash.begin(), hash.end(), hash.begin(), [](char c) { return c >= 'a' && c <= 'f' ? static_cast<char>(c - 32) : c; });
        DWORD session_id{};
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &session_id)) fail(L"无法读取当前会话");
        // Local mutexes are session-scoped, while named pipes share a system
        // namespace. Keep both endpoints in the same user/session boundary.
        auto name = L"MediaView-" + wide(hash) + L"-" + std::to_wstring(session_id);
        pipe_name = L"\\\\.\\pipe\\" + name;
        auto acl = L"D:P(A;;GA;;;" + identity + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1, &security, nullptr)) fail(L"无法创建进程通信权限");
        SECURITY_ATTRIBUTES attributes{sizeof attributes, security, FALSE};
        mutex.value = CreateMutexW(&attributes, TRUE, (L"Local\\" + name).c_str());
        if (!mutex) fail(L"无法创建应用实例"); primary = GetLastError() != ERROR_ALREADY_EXISTS;
    }
    ~Impl() { SetEvent(stop.value); if (worker.joinable()) worker.join(); if (primary) ReleaseMutex(mutex.value); if (security) LocalFree(security); }
    bool wait_io(HANDLE pipe, OVERLAPPED& operation, DWORD& count, DWORD timeout = 3000) {
        HANDLE events[]{stop.value, operation.hEvent}; auto result = WaitForMultipleObjects(2, events, FALSE, timeout);
        if (result != WAIT_OBJECT_0 + 1) { CancelIoEx(pipe, &operation); GetOverlappedResult(pipe, &operation, &count, TRUE); return false; }
        return GetOverlappedResult(pipe, &operation, &count, FALSE) != FALSE;
    }
};
SingleInstanceBroker::SingleInstanceBroker() : impl_(std::make_unique<Impl>()) {}
SingleInstanceBroker::~SingleInstanceBroker() = default;
bool SingleInstanceBroker::isPrimary() const { return impl_->primary; }
bool SingleInstanceBroker::forward(const std::vector<fs::path>& paths) {
    // Relative command-line paths belong to the launching process's working
    // directory, which may differ from that of the already-running window.
    Json values = Json::array(); for (const auto& path : paths) values.push_back(utf8(normalize_root(path).wstring())); auto bytes = values.dump() + "\n";
    if (bytes.size() > 1024 * 1024) return false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!WaitNamedPipeW(impl_->pipe_name.c_str(), 2000)) { std::this_thread::sleep_for(std::chrono::milliseconds(150)); continue; }
        Handle pipe(CreateFileW(impl_->pipe_name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
        if (!pipe) continue;
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr)); OVERLAPPED operation{}; operation.hEvent = event.value; DWORD count{};
        if (WriteFile(pipe.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, &operation) ||
            (GetLastError() == ERROR_IO_PENDING && impl_->wait_io(pipe.value, operation, count))) return count == bytes.size();
    }
    return false;
}
void SingleInstanceBroker::listen(std::function<void(std::vector<fs::path>)> receive) {
    if (!impl_->primary || impl_->worker.joinable()) throw std::logic_error("只有主实例可以接收文件。");
    impl_->worker = std::jthread([state = impl_.get(), receive = std::move(receive)] {
        SECURITY_ATTRIBUTES attributes{sizeof attributes, state->security, FALSE};
        while (WaitForSingleObject(state->stop.value, 0) != WAIT_OBJECT_0) {
            Handle pipe(CreateNamedPipeW(state->pipe_name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, &attributes));
            if (!pipe) return;
            Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr)); OVERLAPPED operation{}; operation.hEvent = event.value; DWORD count{};
            bool connected = ConnectNamedPipe(pipe.value, &operation) != FALSE;
            if (!connected) { auto code = GetLastError(); connected = code == ERROR_PIPE_CONNECTED || (code == ERROR_IO_PENDING && state->wait_io(pipe.value, operation, count, INFINITE)); }
            if (!connected) continue;
            std::string payload;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (payload.size() <= 1024 * 1024 && std::chrono::steady_clock::now() < deadline) {
                std::array<char,4096> buffer{}; ResetEvent(event.value); operation = {}; operation.hEvent = event.value;
                bool read = ReadFile(pipe.value, buffer.data(), static_cast<DWORD>(buffer.size()), &count, &operation) != FALSE;
                if (!read) read = GetLastError() == ERROR_IO_PENDING && state->wait_io(pipe.value, operation, count);
                if (!read || !count) break;
                payload.append(buffer.data(), count); if (payload.find('\n') != std::string::npos) break;
            }
            DisconnectNamedPipe(pipe.value);
            if (payload.size() > 1024 * 1024) continue;
            try {
                auto line = payload.substr(0, payload.find('\n')); auto values = Json::parse(line);
                if (!values.is_array()) continue; std::vector<fs::path> paths;
                for (const auto& value : values) { if (!value.is_string()) throw std::runtime_error("Invalid path"); auto path = wide(value.get<std::string>()); if (path.find(L'\0') != std::wstring::npos) throw std::runtime_error("Invalid path"); paths.emplace_back(path); }
                receive(std::move(paths));
            } catch (...) { /* A malformed peer cannot terminate the receiving instance. */ }
        }
    });
}
}
