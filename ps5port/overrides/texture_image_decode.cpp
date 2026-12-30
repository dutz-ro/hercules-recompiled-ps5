#include "texture_image_decode.h"

#include "../third_party/stb_image.h"
#define QOI_IMPLEMENTATION
#include "qoi.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

namespace {

bool fail(std::string& error, const char* message) {
    error = message;
    return false;
}

uint32_t read_be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

bool probe_impl(const uint8_t* encoded, size_t encoded_size,
                size_t decoded_budget, TextureImageProbe& probe,
                std::string& error) {
    if (!encoded || !encoded_size) return fail(error, "texture image is empty");
    if (encoded_size > TEXTURE_IMAGE_MAX_ENCODED_BYTES)
        return fail(error, "texture image exceeds 64 MiB encoded limit");
    int width = 0, height = 0, channels = 0;
    static const uint8_t png_magic[] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (encoded_size >= QOI_HEADER_SIZE && std::memcmp(encoded, "qoif", 4) == 0) {
        probe.format = TextureImageFormat::Qoi;
        width = static_cast<int>(read_be32(encoded + 4));
        height = static_cast<int>(read_be32(encoded + 8));
        channels = encoded[12];
        if (channels != 3 && channels != 4) return fail(error, "malformed QOI channel count");
    } else if (encoded_size >= sizeof(png_magic) &&
        std::memcmp(encoded, png_magic, sizeof(png_magic)) == 0) {
        probe.format = TextureImageFormat::Png;
        if (!stbi_info_from_memory(encoded, static_cast<int>(encoded_size),
                                   &width, &height, &channels))
            return fail(error, "malformed PNG texture image header");
    } else if (encoded_size >= 2 && encoded[0] == 0xff && encoded[1] == 0xd8) {
        probe.format = TextureImageFormat::Jpeg;
        if (!stbi_info_from_memory(encoded, static_cast<int>(encoded_size),
                                   &width, &height, &channels))
            return fail(error, "malformed JPEG texture image header");
    } else if (encoded_size >= 12 && std::memcmp(encoded, "RIFF", 4) == 0 &&
               std::memcmp(encoded + 8, "WEBP", 4) == 0) {
        return fail(error, "WebP texture images are not supported in the PS5 build");
    } else {
        return fail(error, "texture image must be PNG, JPEG, or QOI");
    }
    if (width <= 0 || height <= 0 || width > static_cast<int>(TEXTURE_IMAGE_MAX_DIMENSION) ||
        height > static_cast<int>(TEXTURE_IMAGE_MAX_DIMENSION))
        return fail(error, "texture image dimensions exceed 8192 pixels per side");
    const uint64_t rgba_bytes = static_cast<uint64_t>(width) * height * 4u;
    if (rgba_bytes > decoded_budget || rgba_bytes > TEXTURE_IMAGE_DEFAULT_DECODED_BUDGET)
        return fail(error, "texture image exceeds decoded RGBA budget (maximum 64 MiB)");
    probe.width = static_cast<uint32_t>(width);
    probe.height = static_cast<uint32_t>(height);
    return true;
}

}  // namespace

bool texture_image_probe(const uint8_t* encoded, size_t encoded_size,
                         size_t decoded_budget, TextureImageProbe& probe,
                         std::string& error) {
    probe = {};
    error.clear();
    TextureImageProbe checked;
    if (!probe_impl(encoded, encoded_size, decoded_budget, checked, error)) return false;
    probe = checked;
    return true;
}

bool texture_image_decode(const uint8_t* encoded, size_t encoded_size,
                          size_t decoded_budget, DecodedTextureImage& image,
                          std::string& error) {
    image = {};
    error.clear();
    TextureImageProbe probe;
    if (!probe_impl(encoded, encoded_size, decoded_budget, probe, error)) return false;
    const size_t rgba_bytes = static_cast<size_t>(probe.width) * probe.height * 4u;
    try {
        DecodedTextureImage decoded;
        decoded.width = probe.width;
        decoded.height = probe.height;
        if (probe.format == TextureImageFormat::Qoi) {
            qoi_desc desc{};
            const auto free_pixels = [](uint8_t* p) { QOI_FREE(p); };
            std::unique_ptr<uint8_t, decltype(free_pixels)> pixels(
                static_cast<uint8_t*>(qoi_decode(encoded, static_cast<int>(encoded_size), &desc, 4)),
                free_pixels);
            if (!pixels) return fail(error, "malformed QOI texture image payload");
            if (desc.width != probe.width || desc.height != probe.height) {
                return fail(error, "QOI dimensions changed during decode");
            }
            decoded.rgba.assign(pixels.get(), pixels.get() + rgba_bytes);
            image = std::move(decoded);
            return true;
        }
        {
            int width = 0, height = 0, channels = 0;
            std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
                stbi_load_from_memory(encoded, static_cast<int>(encoded_size),
                                      &width, &height, &channels, 4), &stbi_image_free);
            if (!pixels) return fail(error, "malformed PNG/JPEG texture image payload");
            if (width != static_cast<int>(probe.width) || height != static_cast<int>(probe.height))
                return fail(error, "texture dimensions changed during decode");
            decoded.rgba.assign(pixels.get(), pixels.get() + rgba_bytes);
        }
        image = std::move(decoded);
        return true;
    } catch (const std::bad_alloc&) {
        return fail(error, "texture image allocation failed");
    }
}
