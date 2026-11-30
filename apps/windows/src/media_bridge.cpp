#include <mv/media_bridge.hpp>
#include <mv/files.hpp>
#include <cmath>

namespace mv {
namespace {
template<class T> T require(MediaResult<T> result) {
    if (!result) {
        if (result.error->kind == MediaErrorKind::cancelled) throw Cancelled();
        throw std::runtime_error(utf8(result.error->message));
    }
    return std::move(result.value);
}
DuplicateFrame fingerprint(const Frame& frame, std::stop_token stop) {
    auto normalized = require(resize_frame(frame, 32, 32, false, stop));
    return duplicate_frame_from_bgra(normalized->bgra, static_cast<int>(normalized->stride));
}
}
DuplicateVisual analyzeMedia(ImageDecoder& images, const MediaEntry& entry, std::stop_token stop) {
    check_cancelled(stop);
    if (entry.kind == MediaKind::Video) {
        auto metadata = require(read_video_metadata(entry.path, stop));
        if (!std::isfinite(metadata.duration_seconds) || metadata.duration_seconds <= 0) throw std::runtime_error("视频时长无效，无法分析画面。");
        DuplicateVisual visual{static_cast<int>(metadata.width), static_cast<int>(metadata.height), metadata.duration_seconds, {}};
        for (double fraction : {.1, .3, .5, .7, .9}) {
            auto frame = require(extract_video_frame(entry.path, metadata.duration_seconds * fraction, 256, stop));
            visual.frames.push_back(fingerprint(*frame, stop));
        }
        return visual;
    }
    auto image = require(images.decode(entry.path, 512, stop));
    if (!image.metadata.full_source_quality || image.quality == PreviewQuality::embedded_preview || image.quality == PreviewQuality::unverified)
        throw std::runtime_error("只有 RAW 预览或未确认的原图质量，已跳过相似分析；仍检查完全重复。");
    DuplicateVisual visual{static_cast<int>(image.metadata.width), static_cast<int>(image.metadata.height), std::nullopt, {}};
    // A first-frame fingerprint cannot represent animation. Empty visual frames
    // keep these files eligible for byte-identical grouping only.
    if (image.animation || image.metadata.frame_count > 1) return visual;
    if (!image.frame) throw std::runtime_error("无法分析文件画面。");
    visual.frames.push_back(fingerprint(*image.frame, stop)); return visual;
}
DuplicateCallbacks makeDuplicateCallbacks(ImageDecoder& images) {
    auto skipped = std::make_shared<size_t>(0);
    return {
        [skipped](const fs::path& root, std::stop_token stop) { auto snapshot = scanCatalog({root}, true, stop); *skipped = snapshot.skipped; return snapshot.entries; },
        [](const fs::path& path) { return readStamp(path); },
        [](const fs::path& path, std::stop_token stop) { return hashFile(path, stop); },
        [&images](const MediaEntry& entry, std::stop_token stop) { return analyzeMedia(images, entry, stop); },
        [](const fs::path& path, const FileStamp& expected) { trashFile(path, expected); },
        [skipped] { return *skipped; }
    };
}
}
