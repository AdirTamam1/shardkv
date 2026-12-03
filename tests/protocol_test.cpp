#include "kvstore/protocol.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace kv;

namespace {

std::vector<std::uint8_t> encode(Opcode op, const std::string& key,
                                 const std::string& value) {
    std::vector<std::uint8_t> out;
    EXPECT_TRUE(encode_request(Request{op, key, value}, out));
    return out;
}

}  // namespace

// --- round trips -----------------------------------------------------------

TEST(ProtocolTest, PutRoundTrips) {
    auto bytes = encode(Opcode::Put, "user:42", "alice");

    Request decoded;
    std::size_t consumed = 0;
    ASSERT_EQ(decode_request(bytes, decoded, consumed), DecodeResult::Ok);

    EXPECT_EQ(decoded.opcode, Opcode::Put);
    EXPECT_EQ(decoded.key, "user:42");
    EXPECT_EQ(decoded.value, "alice");
    EXPECT_EQ(consumed, bytes.size());
}

TEST(ProtocolTest, GetRoundTripsWithEmptyValue) {
    auto bytes = encode(Opcode::Get, "k", "");

    Request decoded;
    std::size_t consumed = 0;
    ASSERT_EQ(decode_request(bytes, decoded, consumed), DecodeResult::Ok);

    EXPECT_EQ(decoded.opcode, Opcode::Get);
    EXPECT_EQ(decoded.key, "k");
    EXPECT_TRUE(decoded.value.empty());
}

TEST(ProtocolTest, EmptyValueIsPreserved) {
    auto bytes = encode(Opcode::Put, "k", "");

    Request decoded;
    std::size_t consumed = 0;
    ASSERT_EQ(decode_request(bytes, decoded, consumed), DecodeResult::Ok);
    EXPECT_TRUE(decoded.value.empty());
}

TEST(ProtocolTest, BinaryPayloadSurvives) {
    // Values are bytes, not text: embedded nulls must come back intact.
    const std::string value("a\0b\0c", 5);
    auto bytes = encode(Opcode::Put, "k", value);

    Request decoded;
    std::size_t consumed = 0;
    ASSERT_EQ(decode_request(bytes, decoded, consumed), DecodeResult::Ok);
    EXPECT_EQ(decoded.value, value);
    EXPECT_EQ(decoded.value.size(), 5u);
}

TEST(ProtocolTest, ResponseRoundTrips) {
    std::vector<std::uint8_t> bytes;
    ASSERT_TRUE(encode_response(Response{Status::Ok, "alice"}, bytes));

    Response decoded;
    std::size_t consumed = 0;
    ASSERT_EQ(decode_response(bytes, decoded, consumed), DecodeResult::Ok);
    EXPECT_EQ(decoded.status, Status::Ok);
    EXPECT_EQ(decoded.value, "alice");
}

// --- truncation ------------------------------------------------------------

// TCP delivers bytes, not messages. Every prefix of a valid frame must be
// reported as Incomplete, never as Ok and never as Malformed.
TEST(ProtocolTest, EveryPrefixIsIncomplete) {
    auto bytes = encode(Opcode::Put, "user:42", "alice");

    for (std::size_t n = 0; n < bytes.size(); ++n) {
        std::vector<std::uint8_t> prefix(bytes.begin(), bytes.begin() + n);
        Request decoded;
        std::size_t consumed = 0;
        EXPECT_EQ(decode_request(prefix, decoded, consumed),
                  DecodeResult::Incomplete)
            << "prefix of length " << n << " was not reported as incomplete";
    }
}

TEST(ProtocolTest, EmptyBufferIsIncomplete) {
    std::vector<std::uint8_t> empty;
    Request decoded;
    std::size_t consumed = 0;
    EXPECT_EQ(decode_request(empty, decoded, consumed), DecodeResult::Incomplete);
}

// --- malformed input -------------------------------------------------------

// The length field is attacker-controlled. Believing it is how a four-byte
// message becomes a four-gigabyte allocation.
TEST(ProtocolTest, OversizedLengthIsRejectedWithoutAllocating) {
    std::vector<std::uint8_t> bytes = {0xFF, 0xFF, 0xFF, 0xFF};

    Request decoded;
    std::size_t consumed = 0;
    EXPECT_EQ(decode_request(bytes, decoded, consumed), DecodeResult::Malformed);
}

TEST(ProtocolTest, LengthBelowMinimumIsMalformed) {
    // length = 2, smaller than opcode + key_len
    std::vector<std::uint8_t> bytes = {0, 0, 0, 2, 1, 0};

    Request decoded;
    std::size_t consumed = 0;
    EXPECT_EQ(decode_request(bytes, decoded, consumed), DecodeResult::Malformed);
}

TEST(ProtocolTest, UnknownOpcodeIsMalformed) {
    auto bytes = encode(Opcode::Put, "k", "v");
    bytes[4] = 99;  // opcode byte

    Request decoded;
    std::size_t consumed = 0;
    EXPECT_EQ(decode_request(bytes, decoded, consumed), DecodeResult::Malformed);
}

// key_len claiming more than the frame holds would read past the buffer.
TEST(ProtocolTest, KeyLengthBeyondFrameIsMalformed) {
    auto bytes = encode(Opcode::Put, "k", "v");
    bytes[5] = 0xFF;  // key_len high byte
    bytes[6] = 0xFF;  // key_len low byte

    Request decoded;
    std::size_t consumed = 0;
    EXPECT_EQ(decode_request(bytes, decoded, consumed), DecodeResult::Malformed);
}

TEST(ProtocolTest, UnknownStatusIsMalformed) {
    std::vector<std::uint8_t> bytes;
    ASSERT_TRUE(encode_response(Response{Status::Ok, "v"}, bytes));
    bytes[4] = 77;

    Response decoded;
    std::size_t consumed = 0;
    EXPECT_EQ(decode_response(bytes, decoded, consumed), DecodeResult::Malformed);
}

// --- stream framing --------------------------------------------------------

// Two messages can arrive in one read. consumed is what lets the caller find
// the second one.
TEST(ProtocolTest, TwoMessagesInOneBuffer) {
    auto first = encode(Opcode::Put, "a", "1");
    auto second = encode(Opcode::Get, "b", "");

    std::vector<std::uint8_t> stream = first;
    stream.insert(stream.end(), second.begin(), second.end());

    Request decoded;
    std::size_t consumed = 0;
    ASSERT_EQ(decode_request(stream, decoded, consumed), DecodeResult::Ok);
    EXPECT_EQ(decoded.key, "a");
    EXPECT_EQ(consumed, first.size());

    std::vector<std::uint8_t> rest(stream.begin() + consumed, stream.end());
    ASSERT_EQ(decode_request(rest, decoded, consumed), DecodeResult::Ok);
    EXPECT_EQ(decoded.key, "b");
    EXPECT_EQ(decoded.opcode, Opcode::Get);
}

// --- encoding limits -------------------------------------------------------

TEST(ProtocolTest, KeyLongerThanSixteenBitsIsRefused) {
    const std::string key(70000, 'k');
    std::vector<std::uint8_t> out;
    EXPECT_FALSE(encode_request(Request{Opcode::Put, key, "v"}, out));
}

TEST(ProtocolTest, OversizedFrameIsRefused) {
    const std::string value(kMaxFrameSize + 1, 'v');
    std::vector<std::uint8_t> out;
    EXPECT_FALSE(encode_request(Request{Opcode::Put, "k", value}, out));
}