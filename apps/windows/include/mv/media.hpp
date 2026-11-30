#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

struct ID3D11Device;
struct IUnknown;

namespace mv {

enum class MediaErrorKind {
    none, cancelled, file_missing, access_denied, corrupt_file, unsupported_format,
    media_feature_pack_missing, codec_missing, raw_codec_missing, device_lost,
    out_of_memory, invalid_metadata, decode_failed
};

struct MediaError {
    MediaErrorKind kind{MediaErrorKind::none};
    HRESULT code{S_OK};
    std::wstring message;
    std::wstring help_url;
    bool retryable{};
};

template<class T> struct MediaResult {
    T value{};
    std::optional<MediaError> error;
    explicit operator bool() const noexcept { return !error.has_value(); }
};

// Pixels are top-down BGRA. Drawing uses premultiplied alpha; duplicate analysis
// must request straight pixels with resize_frame(..., false).
struct Frame {
    std::uint32_t width{}, height{}, stride{};
    std::vector<std::uint8_t> bgra;
    bool premultiplied{true};
    double timestamp_seconds{};
    [[nodiscard]] std::size_t byte_size() const noexcept { return bgra.size(); }
    [[nodiscard]] bool valid() const noexcept;
};

enum class PreviewQuality { full, scaled, embedded_preview, unverified };
struct ImageMetadata {
    std::filesystem::path path;
    std::uint32_t width{}, height{};
    std::uint64_t file_size{};
    std::wstring format;
    std::vector<std::pair<std::wstring, std::wstring>> properties;
    bool raw{}, animated{};
    // Full decoder output is proven separately from its current display size.
    // RAW dimensions alone never establish original sensor decode quality.
    bool full_source_quality{true};
    unsigned frame_count{1};
    unsigned orientation{1};
};

class GifAnimation {
public:
    ~GifAnimation();
    [[nodiscard]] std::size_t frame_count() const noexcept;
    [[nodiscard]] std::uint32_t width() const noexcept;
    [[nodiscard]] std::uint32_t height() const noexcept;
    // Zero means infinite. GIF NETSCAPE loop values count repeats after play 1.
    [[nodiscard]] unsigned total_plays() const noexcept;
    [[nodiscard]] double delay_seconds(std::size_t index) const noexcept;
    MediaResult<std::shared_ptr<const Frame>> frame(std::size_t index, std::stop_token stop = {});
private:
    struct Impl;
    explicit GifAnimation(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    friend class ImageDecoder;
};

struct DecodedImage {
    std::shared_ptr<const Frame> frame;
    ImageMetadata metadata;
    PreviewQuality quality{PreviewQuality::full};
    std::shared_ptr<GifAnimation> animation;
    // An embedded RAW preview is usable for viewing, but never for visual hashes.
    [[nodiscard]] bool full_quality() const noexcept { return quality == PreviewQuality::full; }
};

class ImageDecoder {
public:
    ImageDecoder();
    ~ImageDecoder();
    ImageDecoder(const ImageDecoder&) = delete;
    ImageDecoder& operator=(const ImageDecoder&) = delete;
    // Synchronous, worker-thread APIs. stop_token and invalidate() suppress stale
    // results. Decode has a 256 MiB/6-item cache; thumbnails 32 MiB/128 items.
    MediaResult<DecodedImage> decode(const std::filesystem::path&, unsigned maximum_dimension = 0,
                                    std::stop_token stop = {}, bool animate = true);
    MediaResult<std::shared_ptr<const Frame>> thumbnail(const std::filesystem::path&, unsigned maximum_dimension = 160,
                                                       std::stop_token stop = {});
    MediaResult<ImageMetadata> metadata(const std::filesystem::path&, std::stop_token stop = {});
    void invalidate(const std::optional<std::filesystem::path>& path = std::nullopt);
private:
    DecodedImage decode_source(const std::filesystem::path&, unsigned maximum_dimension, std::stop_token, bool animate);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Deterministic bilinear resize for display and 32x32 duplicate input.
MediaResult<std::shared_ptr<const Frame>> resize_frame(const Frame&, unsigned width, unsigned height,
                                                       bool premultiplied = true, std::stop_token stop = {});
[[nodiscard]] bool is_raw_extension(const std::filesystem::path&);

struct VideoMetadata {
    std::filesystem::path path;
    std::uint32_t width{}, height{};
    std::uint32_t encoded_width{}, encoded_height{};
    unsigned rotation{}; // Counter-clockwise, MF_MT_VIDEO_ROTATION.
    double duration_seconds{};
    double frame_rate{};
    std::uint64_t file_size{};
    std::wstring codec;
    std::vector<std::pair<std::wstring, std::wstring>> properties;
};

struct MediaCapabilities {
    bool media_foundation{};
    bool media_engine{};
    std::optional<MediaError> error;
};
MediaCapabilities media_capabilities();
MediaResult<VideoMetadata> read_video_metadata(const std::filesystem::path&, std::stop_token stop = {});
MediaResult<std::shared_ptr<const Frame>> extract_video_frame(const std::filesystem::path&, double position_seconds,
                                                            unsigned maximum_dimension = 512, std::stop_token stop = {});

struct PlaybackSnapshot {
    std::filesystem::path path;
    std::uint64_t generation{};
    bool ready{}, playing{}, seeking{}, ended{}, visible{true};
    bool first_frame_ready{}, muted{};
    double position{}, duration{}, volume{1.0};
    std::uint32_t width{}, height{};
    std::optional<MediaError> error;
};

class VideoPlayer {
public:
    VideoPlayer();
    ~VideoPlayer();
    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;
    // All methods except snapshot() run on the UI/render owner thread. notify may
    // run on an MF callback thread: only PostMessage/invalidate an atomic flag.
    // device may be null for software decoding. No MF DLL is statically imported.
    std::optional<MediaError> initialize(ID3D11Device* device, std::function<void()> notify);
    std::optional<MediaError> open(const std::filesystem::path&, std::uint64_t generation, bool autoplay = false);
    void stop();
    void play();
    void pause();
    void toggle();
    void seek(double seconds, bool approximate = false);
    void set_volume(double volume);
    void set_muted(bool muted);
    void set_visible(bool visible);
    [[nodiscard]] PlaybackSnapshot snapshot() const;
    // Call after a wake and while playing. First/paused seek frames are marked
    // dirty by MF callbacks, so they do not depend on a running playback timer.
    [[nodiscard]] bool on_video_tick();
    HRESULT transfer_current_frame(IUnknown* destination_surface, const RECT& destination);
    // Recreates the engine on the replacement device and restores play intent.
    std::optional<MediaError> reset_device(ID3D11Device* device);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mv
