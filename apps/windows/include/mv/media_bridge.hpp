#pragma once
#include <mv/core.hpp>
#include <mv/media.hpp>
namespace mv {
DuplicateVisual analyzeMedia(ImageDecoder& images, const MediaEntry& entry, std::stop_token stop = {});
// Callbacks borrow images; it must outlive the scan and its analysis workers.
DuplicateCallbacks makeDuplicateCallbacks(ImageDecoder& images);
}
