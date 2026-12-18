#include "SdlImageUtils.h"
#include <stb_image.h>
#include <memory>

namespace render {

const DecodedImage* ImageCache::get(const std::string& url) {
    auto it = cache_.find(url);
    if (it != cache_.end()) return it->second.get();

    if (!provider_) return nullptr;

    auto img = std::make_unique<DecodedImage>();
    if (!provider_(url, *img)) return nullptr;

    const DecodedImage* result = img.get();
    cache_.emplace(url, std::move(img));
    return result;
}

void ImageCache::clear() {
    cache_.clear();
}

std::uint8_t* alloc_image_buffer(std::size_t size) {
    return static_cast<std::uint8_t*>(std::malloc(size));
}

void free_image_buffer(std::uint8_t* ptr) {
    std::free(ptr);
}

} // namespace render