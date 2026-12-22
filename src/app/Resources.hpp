#pragma once

#include <cstddef>
#include <cstdint>

// Read-only access to the bundled app resources (fonts, SVG icons). On Windows
// they are RCDATA resources compiled into the executable (app.rc); elsewhere
// they are read once from the source tree's src/app/resources folder.
namespace resources {

struct Blob {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    explicit operator bool() const { return data != nullptr && size > 0; }
};

// `id` is one of the IDR_* values in resource_ids.h. The memory stays valid
// for the life of the process. Returns an empty blob when missing.
Blob load(int id);

}  // namespace resources
