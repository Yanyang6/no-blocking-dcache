#pragma once

#include <array>
#include <cstdint>
#include <stdexcept>

using Line = std::array<uint32_t, 8>;

// Verilator places the last packed struct field in the least significant bits.
// rd_req = {addr, id}; wr_req = {addr, id, data}; rd_resp = {data, id, error}.
inline uint64_t line_header(uint32_t addr, unsigned id) {
    return (uint64_t(addr) << 3) | id;
}

template<class Wide>
void put_write(Wide& bits, uint32_t addr, unsigned id, const Line& data) {
    for (unsigned i = 0; i < 8; ++i) bits[i] = data[i];
    uint64_t header = line_header(addr, id);
    bits[8] = uint32_t(header);
    bits[9] = header >> 32;
}

template<class Wide>
void put_read_response(Wide& bits, const Line& data, unsigned id, bool error) {
    bits[0] = (id << 1) | error;
    for (unsigned i = 0; i < 8; ++i) {
        bits[i] |= data[i] << 4;
        bits[i+1] = data[i] >> 28;
    }
}

template<class Wide>
Line read_response_data(const Wide& bits) {
    Line data;
    for (unsigned i = 0; i < 8; ++i)
        data[i] = (bits[i] >> 4) | (bits[i+1] << 28);
    return data;
}
