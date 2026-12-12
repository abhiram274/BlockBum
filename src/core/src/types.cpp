#include "blockbum/core/types.hpp"
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace blockbum::core {

std::string to_hex(std::span<const uint8_t> bytes) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (uint8_t byte : bytes) {
        oss << std::setw(2) << static_cast<int>(byte);
    }
    return oss.str();
}

std::vector<uint8_t> from_hex(std::string_view hex_str) {
    if (hex_str.size() % 2 != 0) {
        throw std::invalid_argument("Hex string must have an even number of characters");
    }

    auto nibble = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(10 + (c - 'a'));
        if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(10 + (c - 'A'));
        throw std::invalid_argument("Invalid non-hexadecimal character in hex string");
    };

    std::vector<uint8_t> bytes;
    bytes.reserve(hex_str.size() / 2);

    for (size_t i = 0; i < hex_str.size(); i += 2) {
        uint8_t hi = nibble(hex_str[i]);
        uint8_t lo = nibble(hex_str[i + 1]);
        bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }

    return bytes;
}

} // namespace blockbum::core
