/**
 * @file base/bytes_units.h
 * @brief Literal suffixes for clear byte-size semantics.
 *
 */
#ifndef MGKL_MEMPOOL_BASE_BYTES_UNITS_H_
#define MGKL_MEMPOOL_BASE_BYTES_UNITS_H_

#include <cstddef>

namespace mgkl {
    /// @brief Converts an integer literal to bytes.
    /// @param[in] n Literal value in B.
    /// @return Value in bytes.
    constexpr size_t operator""_B(unsigned long long n) {
        return static_cast<size_t>(n) * 1u;
    }

    /// @brief Converts an integer literal in KiB to bytes.
    /// @param[in] n Literal value in KiB.
    /// @return Value in bytes.
    constexpr size_t operator""_KiB(unsigned long long n) {
        return static_cast<size_t>(n) * 1024u;
    }

    /// @brief Converts an integer literal in MiB to bytes.
    /// @param[in] n Literal value in MiB.
    /// @return Value in bytes.
    constexpr size_t operator""_MiB(unsigned long long n) {
        return static_cast<size_t>(n) * 1024u * 1_KiB;
    }

    /// @brief Converts an integer literal in GiB to bytes.
    /// @param[in] n Literal value in GiB.
    /// @return Value in bytes.
    constexpr size_t operator""_GiB(unsigned long long n) {
        return static_cast<size_t>(n) * 1024u * 1_MiB;
    }
} // namespace mgkl

#endif  // MGKL_MEMPOOL_BASE_BYTES_UNITS_H_
