#pragma once

#include "RenderInterfaces.h"
#include <string>
#include <unordered_map>
#include <memory>

namespace render {

class ImageCache {
public:
    using Provider = std::function<bool(const std::string&, DecodedImage&)>;

    explicit ImageCache(Provider provider = nullptr) : provider_(std::move(provider)) {}

    const DecodedImage* get(const std::string& url);
    void clear();

private:
    Provider provider_;
    std::unordered_map<std::string, std::unique_ptr<DecodedImage>> cache_;
};

std::uint8_t* alloc_image_buffer(std::size_t size);
void free_image_buffer(std::uint8_t* ptr);

} // namespace render