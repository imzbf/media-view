#include <mv/files.hpp>
#include <iostream>
#include <fstream>
#include <functional>
#include <cstdlib>

namespace {
int passed = 0;
void check(bool success, const char* text) { if (!success) throw std::runtime_error(text); }
template<class F> void rejects(F action, const char* text) { bool rejected = false; try { action(); } catch (...) { rejected = true; } check(rejected, text); }
void put(const mv::fs::path& path, std::string_view data) { mv::fs::create_directories(path.parent_path()); std::ofstream stream(path, std::ios::binary); stream << data; if (!stream) throw std::runtime_error("write fixture"); }
void test(const char* name, const std::function<void()>& action) { action(); ++passed; std::cout << "PASS " << name << '\n'; }
}
int main() {
    wchar_t temporary[MAX_PATH]{}; GetTempPathW(MAX_PATH, temporary);
    auto root = mv::fs::path(temporary) / (L"MediaView native files 中文 " + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    try {
        mv::fs::create_directory(root);
        test("stamp and SHA-256 preserve file identity", [&] {
            auto file = root / L"身份.jpg"; put(file, "abc"); auto before = mv::readStamp(file);
            check(mv::hashFile(file) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA mismatch");
            check(before.length == 3 && before.modified_ticks > 600000000000000000LL, "stamp tick/length mismatch");
            mv::fs::rename(file, root / L"moved.jpg"); put(file, "abc"); check(before != mv::readStamp(file), "replacement identity accepted");
            rejects([&] { mv::trashFile(file, before); }, "replacement was not rejected"); check(mv::fs::exists(file), "replacement deleted");
        });
        test("catalog natural ordering, preferred anchor and shallow scope", [&] {
            auto dir = root / L"catalog"; put(dir / L"image10.jpg", "a"); put(dir / L"image2.jpg", "b"); put(dir / L".hidden.jpg", "c"); put(dir / L"nested" / L"video.mov", "d");
            auto shallow = mv::scanCatalog({dir / L"image10.jpg"}, false); check(shallow.entries.size() == 2 && shallow.preferred == dir / L"image10.jpg", "shallow/anchor");
            check(shallow.entries[0].path.filename() == L"image2.jpg", "natural order"); check(mv::scanCatalog({dir}, true).entries.size() == 3, "recursive count");
            auto chosen = mv::scanCatalog({dir / L"missing.png", dir}); check(chosen.root == dir, "first valid input");
        });
        test("cancelled scan and hash reject work", [&] {
            std::stop_source stop; stop.request_stop(); rejects([&] { mv::scanCatalog({root}, true, stop.get_token()); }, "scan cancellation");
            rejects([&] { mv::hashFile(root / L"身份.jpg", stop.get_token()); }, "hash cancellation");
        });
        test("record compatibility, integer precision and invalid records retained", [&] {
            mv::RecordStore records(root / L"records"); mv::Json value{{"Hash", UINT64_MAX}, {"Ticks", 639053064000000000LL}, {"Name", "中文"}};
            records.save("Selections", "key", value); check(*records.load("Selections", "key") == value, "JSON roundtrip");
            check(records.recordPath("Selections", "key").filename() == mv::wide(mv::sha256("key")) + L".json", "record filename");
            auto file = records.recordPath("Selections", "broken"); put(file, "{broken"); rejects([&] { records.load("Selections", "broken"); }, "invalid JSON accepted"); check(mv::fs::file_size(file) == 7, "invalid JSON overwritten");
            rejects([&] { records.save("../escape", "key", value); }, "category traversal"); rejects([&] { records.saveNamed(L"../escape", value); }, "named traversal");
            check(!records.load("Selections", "missing"), "missing record");
        });
        test("exports preserve bytes and suffix colliding basenames", [&] {
            auto a = root / L"a" / L"original.raw", b = root / L"b" / L"original.raw"; put(a, std::string_view("first\0bytes", 11)); put(b, "second bytes");
            auto result = mv::exportOriginals({a, b}, L"照片", root);
            check(result.copied.size() == 2 && result.failures.empty(), "copy result");
            check(result.copied[0].filename() == L"original.raw" && result.copied[1].filename() == L"original（2）.raw", "suffix");
            check(mv::hashFile(a) == mv::hashFile(result.copied[0]) && mv::hashFile(b) == mv::hashFile(result.copied[1]), "copy content");
            auto second = mv::exportOriginals({a}, L"照片", root); check(second.directory != result.directory, "existing directory overwritten");
        });
        test("export cancellation retains only completed copies", [&] {
            auto a = root / L"a" / L"original.raw", b = root / L"b" / L"original.raw";
            std::stop_source stop; auto result = mv::exportOriginals({a,b}, L"取消", root, stop.get_token(), [&](size_t done,size_t) { if (done == 1) stop.request_stop(); });
            check(result.cancelled && result.copied.size() == 1 && mv::fs::exists(result.copied[0]), "cancelled copy lost");
            auto count = std::distance(mv::fs::directory_iterator(root), mv::fs::directory_iterator{});
            rejects([&] { mv::exportOriginals({a}, L"预取消", root, stop.get_token()); }, "pre-cancel accepted");
            check(count == std::distance(mv::fs::directory_iterator(root), mv::fs::directory_iterator{}), "pre-cancel created directory");
        });
        test("bad exports report failure and continue", [&] {
            auto good = root / L"a" / L"original.raw";
            auto result = mv::exportOriginals({root / L"missing.raw", good}, L"部分失败", root);
            check(result.copied.size() == 1 && result.failures.size() == 1, "partial copy semantics");
            for (const auto& file : mv::fs::directory_iterator(result.directory)) check(file.path().filename().wstring().front() != L'.', "temporary copy remains");
        });
        test("directory sources are rejected", [&] { rejects([&] { mv::readStamp(root); }, "directory stamp accepted"); });
        test("real Recycle Bin operation confirms recycled item", [&] {
            auto file = root / L"recycle-test.jpg"; put(file, "MediaView disposable recycle fixture"); mv::trashFile(file, mv::readStamp(file)); check(!mv::fs::exists(file), "recycle failed");
        });
        mv::fs::remove_all(root);
        std::cout << passed << " file tests passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << "\nFixtures retained: " << mv::utf8(root.wstring()) << '\n'; return 1; }
}
