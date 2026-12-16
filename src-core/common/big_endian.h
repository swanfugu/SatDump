#pragma once

/**
 * @file big_endian.h
 * @brief Big endian integer structs. Only made of bytes, so they can be
 * used in packed structures on any compiler
 */

#include <cstddef>
#include <cstdint>

class be_uint16_t
{
public:
    be_uint16_t() {}
    be_uint16_t(uint16_t v) : b{uint8_t(v >> 8), uint8_t(v)} {}
    operator uint16_t() const { return uint16_t(b[0] << 8 | b[1]); }

private:
    uint8_t b[2] = {0, 0};
};

class be_uint32_t
{
public:
    be_uint32_t() {}
    be_uint32_t(uint32_t v) : b{uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)} {}
    operator uint32_t() const { return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | uint32_t(b[3]); }

private:
    uint8_t b[4] = {0, 0, 0, 0};
};

struct be_uint48_t
{
    uint8_t bytes[6];

    uint64_t value() const
    {
        return ((uint64_t)bytes[0] << 40) | ((uint64_t)bytes[1] << 32) | ((uint64_t)bytes[2] << 24) | ((uint64_t)bytes[3] << 16) | ((uint64_t)bytes[4] << 8) | ((uint64_t)bytes[5]);
    }

    operator uint64_t() const { return value(); }
};
