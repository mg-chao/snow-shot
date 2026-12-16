#pragma once

#include <stdexcept>

namespace snow_shot::tests {

// Let main unwind the QApplication and storage guards before static Qt objects are destroyed.
inline void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

} // namespace snow_shot::tests
