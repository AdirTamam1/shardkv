#include "kvstore/protocol.hpp"

#include <cstring>

namespace kv {

namespace {

// Big-endian, written out by hand rather than with htonl, so the byte order
// is visible in the code and does not depend on the host.
void write_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void write_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

std::uint32_t read_u32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::uint16_t read_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

bool valid_opcode(std::uint8_t v) {
    return v == static_cast<std::uint8_t>(Opcode::Put) ||
           v == static_cast<std::uint8_t>(Opcode::Get) ||
           v == static_cast<std::uint8_t>(Opcode::Delete);
}

bool valid_status(std::uint8_t v) {
    return v == static_cast<std::uint8_t>(Status::Ok) ||
           v == static_cast<std::uint8_t>(Status::NotFound) ||
           v == static_cast<std::uint8_t>(Status::Error);
}

}  // namespace

DecodeResult decode_request(const std::vector<std::uint8_t>& buffer,
                            Request& out,
                            std::size_t& consumed) {
    constexpr std::size_t kHeaderSize = 4;

    if (buffer.size() < kHeaderSize) {
        return DecodeResult::Incomplete;
    }

    const std::uint32_t length = read_u32(buffer.data());

    // Refuse before allocating anything: length comes from the wire.
    if (length > kMaxFrameSize) {
        return DecodeResult::Malformed;
    }
    // opcode (1) + key_len (2) is the smallest possible body.
    if (length < 3) {
        return DecodeResult::Malformed;
    }
    if (buffer.size() < kHeaderSize + length) {
        return DecodeResult::Incomplete;
    }

    const std::uint8_t* body = buffer.data() + kHeaderSize;

    if (!valid_opcode(body[0])) {
        return DecodeResult::Malformed;
    }
    const std::uint16_t key_len = read_u16(body + 1);

    // key_len must fit inside what length promised.
    if (static_cast<std::size_t>(key_len) + 3 > length) {
        return DecodeResult::Malformed;
    }

    const std::size_t value_len = length - 3 - key_len;

    out.opcode = static_cast<Opcode>(body[0]);
    out.key.assign(reinterpret_cast<const char*>(body + 3), key_len);
    out.value.assign(reinterpret_cast<const char*>(body + 3 + key_len), value_len);

    consumed = kHeaderSize + length;
    return DecodeResult::Ok;
}

DecodeResult decode_response(const std::vector<std::uint8_t>& buffer,
                             Response& out,
                             std::size_t& consumed) {
    constexpr std::size_t kHeaderSize = 4;

    if (buffer.size() < kHeaderSize) {
        return DecodeResult::Incomplete;
    }

    const std::uint32_t length = read_u32(buffer.data());

    if (length > kMaxFrameSize) {
        return DecodeResult::Malformed;
    }
    if (length < 1) {
        return DecodeResult::Malformed;
    }
    if (buffer.size() < kHeaderSize + length) {
        return DecodeResult::Incomplete;
    }

    const std::uint8_t* body = buffer.data() + kHeaderSize;

    if (!valid_status(body[0])) {
        return DecodeResult::Malformed;
    }

    out.status = static_cast<Status>(body[0]);
    out.value.assign(reinterpret_cast<const char*>(body + 1), length - 1);

    consumed = kHeaderSize + length;
    return DecodeResult::Ok;
}

bool encode_request(const Request& request, std::vector<std::uint8_t>& out) {
    if (request.key.size() > 0xFFFF) {
        return false;
    }
    const std::size_t length = 3 + request.key.size() + request.value.size();
    if (length > kMaxFrameSize) {
        return false;
    }

    out.clear();
    out.reserve(4 + length);

    write_u32(out, static_cast<std::uint32_t>(length));
    out.push_back(static_cast<std::uint8_t>(request.opcode));
    write_u16(out, static_cast<std::uint16_t>(request.key.size()));
    out.insert(out.end(), request.key.begin(), request.key.end());
    out.insert(out.end(), request.value.begin(), request.value.end());

    return true;
}

bool encode_response(const Response& response, std::vector<std::uint8_t>& out) {
    const std::size_t length = 1 + response.value.size();
    if (length > kMaxFrameSize) {
        return false;
    }

    out.clear();
    out.reserve(4 + length);

    write_u32(out, static_cast<std::uint32_t>(length));
    out.push_back(static_cast<std::uint8_t>(response.status));
    out.insert(out.end(), response.value.begin(), response.value.end());

    return true;
}

}  // namespace kv