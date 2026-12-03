#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace kv {

// Wire format, all integers big-endian ("network byte order"):
//
//   request:  [ length: 4 ][ opcode: 1 ][ key_len: 2 ][ key ][ value ]
//   response: [ length: 4 ][ status: 1 ][ value ]
//
// length counts the bytes that follow it. TCP is a byte stream with no
// message boundaries in it, so the length prefix is what puts them back.
//
// This component never touches a socket: it decodes from a buffer and encodes
// into one, which is what makes truncated and malformed frames testable
// without a network.

enum class Opcode : std::uint8_t {
    Put = 1,
    Get = 2,
    Delete = 3,
};

enum class Status : std::uint8_t {
    Ok = 0,
    NotFound = 1,
    Error = 2,
};

struct Request {
    Opcode opcode;
    std::string key;
    std::string value;  // empty for Get and Delete
};

struct Response {
    Status status;
    std::string value;  // empty unless status is Ok on a Get
};

// What a decode attempt concluded.
enum class DecodeResult {
    Ok,          // a complete message was decoded
    Incomplete,  // valid so far, but more bytes are needed
    Malformed,   // this stream cannot be recovered; close the connection
};

// A frame larger than this is refused rather than allocated. The length field
// is attacker-controlled: believing it is how a two-byte message turns into a
// four-gigabyte allocation.
inline constexpr std::uint32_t kMaxFrameSize = 1u << 20;  // 1 MiB

// Decodes one request from the front of buffer.
//
// On Ok, consumed is set to the number of bytes the message occupied, and the
// caller must remove them from its buffer. On Incomplete, nothing is consumed
// and the caller should read more. On Malformed, the stream is unusable.
DecodeResult decode_request(const std::vector<std::uint8_t>& buffer,
                            Request& out,
                            std::size_t& consumed);

DecodeResult decode_response(const std::vector<std::uint8_t>& buffer,
                             Response& out,
                             std::size_t& consumed);

// Encoding cannot fail for values within kMaxFrameSize; oversized input is
// the caller's error and is reported by returning false.
bool encode_request(const Request& request, std::vector<std::uint8_t>& out);
bool encode_response(const Response& response, std::vector<std::uint8_t>& out);

}  // namespace kv