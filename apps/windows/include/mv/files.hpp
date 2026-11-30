#pragma once
#include <windows.h>
#include <mv/core.hpp>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace mv {
struct CatalogSnapshot {
    std::filesystem::path root;
    std::vector<MediaEntry> entries;
    std::optional<std::filesystem::path> preferred;
    bool complete = false;
    size_t skipped = 0;
};
std::optional<MediaKind> kindForPath(const std::filesystem::path& path);
CatalogSnapshot scanCatalog(const std::vector<std::filesystem::path>& inputs, bool recursive = true,
    std::stop_token stop = {}, const std::function<void(const CatalogSnapshot&)>& progress = {});
FileStamp readStamp(const std::filesystem::path& path);
std::string hashFile(const std::filesystem::path& path, std::stop_token stop = {});
void trashFile(const std::filesystem::path& path, const std::optional<FileStamp>& expected = {},
    std::stop_token stop = {});
void copyToClipboard(HWND owner, const std::filesystem::path& path);
void reveal(const std::filesystem::path& path);
std::filesystem::path appDataDirectory();
std::wstring fileErrorText(const std::exception& error);

struct ExportFailure { std::filesystem::path source; std::wstring message; };
struct ExportResult {
    std::filesystem::path directory;
    std::vector<std::filesystem::path> copied;
    std::vector<ExportFailure> failures;
    bool cancelled = false;
};
// Cancellation removes only the unfinished temporary; completed copies remain
// in copied. Existing destination files are never replaced.
ExportResult exportOriginals(const std::vector<std::filesystem::path>& sources,
    const std::wstring& rootName, const std::filesystem::path& destination,
    std::stop_token stop = {}, const std::function<void(size_t, size_t)>& progress = {});

class RecordStore {
public:
    explicit RecordStore(std::filesystem::path directory = {});
    std::filesystem::path recordPath(const std::string& category, const std::string& key) const;
    std::optional<nlohmann::json> load(const std::string& category, const std::string& key) const;
    void save(const std::string& category, const std::string& key, const nlohmann::json& record);
    std::optional<nlohmann::json> loadNamed(const std::wstring& filename) const;
    void saveNamed(const std::wstring& filename, const nlohmann::json& record);
    const std::filesystem::path& directory() const { return directory_; }
private:
    std::filesystem::path directory_;
    mutable std::mutex mutex_;
};

// The callback runs on the pipe thread; the window must post its work to its UI thread.
class SingleInstanceBroker {
public:
    SingleInstanceBroker();
    ~SingleInstanceBroker();
    SingleInstanceBroker(const SingleInstanceBroker&) = delete;
    SingleInstanceBroker& operator=(const SingleInstanceBroker&) = delete;
    bool isPrimary() const;
    bool forward(const std::vector<std::filesystem::path>& paths);
    void listen(std::function<void(std::vector<std::filesystem::path>)> receive);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
