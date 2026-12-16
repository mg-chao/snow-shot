#include "snow/image/format.h"

#include <algorithm>

namespace snow::image {

Format format_from_extension(std::string_view name) noexcept {
    const auto separator = name.find_last_of("./\\");
    if (separator != std::string_view::npos)
        name.remove_prefix(separator + 1);
    if (name.empty())
        return Format::unknown;

    struct Extension {
        std::string_view suffix;
        Format format;
    };
    static constexpr Extension extensions[]{
        {"bmp", Format::bmp},   {"cur", Format::cur},   {"gif", Format::gif},
        {"ico", Format::ico},   {"jfif", Format::jpeg}, {"jpeg", Format::jpeg},
        {"jpg", Format::jpeg},  {"pbm", Format::pbm},   {"pgm", Format::pgm},
        {"png", Format::png},   {"ppm", Format::ppm},   {"svg", Format::svg},
        {"svgz", Format::svgz}, {"xbm", Format::xbm},   {"xpm", Format::xpm},
        {"heic", Format::heif}, {"heif", Format::heif}, {"hif", Format::heif},
        {"avif", Format::avif}, {"jxl", Format::jxl},   {"exr", Format::exr},
        {"webp", Format::webp}, {"tif", Format::tiff},  {"tiff", Format::tiff},
    };
    for (const auto& [suffix, format] : extensions) {
        if (name.size() == suffix.size() &&
            std::equal(name.begin(), name.end(), suffix.begin(), [](char value, char expected) {
                return (value >= 'A' && value <= 'Z' ? value - 'A' + 'a' : value) == expected;
            }))
            return format;
    }
    return Format::unknown;
}

} // namespace snow::image
