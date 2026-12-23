#ifndef __E_LIBHIT_ARG_BIND_HPP__
#define __E_LIBHIT_ARG_BIND_HPP__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include "lib2.h"

/*
 * Zero-copy, zero-allocation argument deserializer for E-language (ELib) command handlers.
 *
 * Design:
 *   - No callback, no context object, no heap allocation, and no payload copying.
 *   - Single entry point: `auto args = e_bind::parse<MyArgs>(pArgInf, nArgCount);`.
 *   - Supports scalar types, enums, dates, text, byte sets, multi-dimensional arrays,
 *     window/menu units, statement call data, callback function pointers, single- and
 *     multi-level pointers, non-const lvalue references (e.g. `int&`), compound types,
 *     and arbitrarily nested flat aggregate structs.
 *
 * Important caveat:
 *   - Do NOT declare `const T&` members in your target struct. C++20 cannot distinguish
 *     `const T&` from a by-value `T` via aggregate probe alone, so it would bind to a
 *     temporary returned by `val_proxy` and dangle. Use `T`, `T&`, or `const T*` instead.
 */
namespace e_bind
{
    // Snake-case aliases for E-language's argument descriptor types.
    // These are exact aliases so they stay ABI-compatible with extern "C" signatures.
    using mdata_inf = MDATA_INF;
    using pmdata_inf = PMDATA_INF;

    /*
     * E-language byte set (SDT_BIN) zero-copy views.
     * Binary layout: [int32 version = 1][int32 size][uint8_t data[size]]
     * The payload immediately follows the 8-byte packed header.
     */
#pragma pack(push, 1)
    struct e_bin_header
    {
        std::int32_t version; // Format version; E-language always writes 1.
        std::int32_t size;    // Payload length in bytes (may be 0 for an empty byte set).

        // Returns a pointer to the payload bytes right after the header, or nullptr if empty.
        const std::uint8_t* data() const noexcept
        {
            return size > 0 ? reinterpret_cast<const std::uint8_t*>(this + 1) : nullptr;
        }

        std::uint8_t* data() noexcept
        {
            return size > 0 ? reinterpret_cast<std::uint8_t*>(this + 1) : nullptr;
        }

        bool empty() const noexcept { return size <= 0; }

        // Returns a read-only span over the payload without copying any bytes.
        // Caller must ensure the underlying E-language buffer outlives the span.
        std::span<const std::uint8_t> as_span() const noexcept
        {
            return empty() ? std::span<const std::uint8_t>{}
                           : std::span<const std::uint8_t>{ data(), static_cast<std::size_t>(size) };
        }

        std::uint8_t* begin() noexcept             { return empty() ? nullptr : data(); }
        std::uint8_t* end() noexcept               { return empty() ? nullptr : data() + static_cast<std::size_t>(size); }
        const std::uint8_t* begin() const noexcept { return empty() ? nullptr : data(); }
        const std::uint8_t* end() const noexcept   { return empty() ? nullptr : data() + static_cast<std::size_t>(size); }
    };

    /*
     * E-language array (DT_IS_ARY / m_pAryData) zero-copy views.
     * Binary layout: [int32 dim_count][int32 dim_size[dim_count]][Element data[...]]
     * Note: E-language does NOT store a total element count directly; it stores
     * the rank followed by each dimension's length (matching GetAryElementInf in fnshare.cpp).
     */
    struct e_array_header
    {
        std::int32_t dim_count; // Number of dimensions (>= 1 for valid arrays).

        // Returns a pointer to the array of dimension lengths, or nullptr if dim_count <= 0.
        const std::int32_t* dims_ptr() const noexcept
        {
            return dim_count > 0 ? reinterpret_cast<const std::int32_t*>(this + 1) : nullptr;
        }

        std::int32_t* dims_ptr() noexcept
        {
            return dim_count > 0 ? reinterpret_cast<std::int32_t*>(this + 1) : nullptr;
        }

        // Returns a read-only span containing the length of each dimension.
        std::span<const std::int32_t> dims() const noexcept
        {
            return dim_count > 0
                ? std::span<const std::int32_t>{ dims_ptr(), static_cast<std::size_t>(dim_count) }
            : std::span<const std::int32_t>{};
        }

        // Multiplies all dimension lengths to compute the total element count.
        // Guards against non-positive dimensions and size_t multiplication overflow;
        // returns 0 on any invalid or overflowing header.
        std::size_t total_count() const noexcept
        {
            if (dim_count <= 0) return 0;
            const std::int32_t* d = dims_ptr();
            std::size_t total = 1;
            constexpr std::size_t max_size = (std::numeric_limits<std::size_t>::max)();
            for (std::int32_t i = 0; i < dim_count; ++i)
            {
                if (d[i] <= 0) return 0;
                const auto dim = static_cast<std::size_t>(d[i]);
                if (total > max_size / dim) return 0;
                total *= dim;
            }
            return total;
        }

        // Returns a pointer to the first element, skipping the header and dimension table.
        const void* raw_data() const noexcept
        {
            if (dim_count <= 0) return nullptr;
            return reinterpret_cast<const std::byte*>(this + 1)
                + static_cast<std::size_t>(dim_count) * sizeof(std::int32_t);
        }

        void* raw_data() noexcept
        {
            if (dim_count <= 0) return nullptr;
            return reinterpret_cast<std::byte*>(this + 1)
                + static_cast<std::size_t>(dim_count) * sizeof(std::int32_t);
        }

        // Iterates over the dimension lengths (`dim_size[0..dim_count)`).
        // For typed element iteration, use `e_array<T>::begin()/end()`.
        std::int32_t* begin() noexcept             { return dim_count > 0 ? dims_ptr() : nullptr; }
        std::int32_t* end() noexcept               { return dim_count > 0 ? dims_ptr() + static_cast<std::size_t>(dim_count) : nullptr; }
        const std::int32_t* begin() const noexcept { return dim_count > 0 ? dims_ptr() : nullptr; }
        const std::int32_t* end() const noexcept   { return dim_count > 0 ? dims_ptr() + static_cast<std::size_t>(dim_count) : nullptr; }
    };
#pragma pack(pop)

    // Lightweight non-owning byte-set view (pointer + length only).
    // Handy when you do not need the `version` header field.
    struct e_bin
    {
        std::uint8_t* data = nullptr;
        std::int32_t size = 0;

        bool empty() const noexcept { return data == nullptr || size <= 0; }

        std::span<const std::uint8_t> as_span() const noexcept
        {
            return empty() ? std::span<const std::uint8_t>{}
                           : std::span<const std::uint8_t>{ data, static_cast<std::size_t>(size) };
        }
        std::uint8_t* begin() noexcept { return empty() ? nullptr : data; }
        std::uint8_t* end() noexcept { return empty() ? nullptr : data + static_cast<std::size_t>(size); }
        const std::uint8_t* begin() const noexcept { return empty() ? nullptr : data; }
        const std::uint8_t* end() const noexcept   { return empty() ? nullptr : data + static_cast<std::size_t>(size); }
    };

    // Typed non-owning view over an E-language array buffer.
    // Watch out: for text or byte-set arrays, individual element pointers may be nullptr.
    // Also do not mutate read-only buffers passed without AS_RECEIVE_VAR semantics.
    template <typename T>
    struct e_array
    {
        e_array_header* header = nullptr;

        bool empty() const noexcept { return header == nullptr || total_count() == 0; }
        std::int32_t dim_count() const noexcept { return header ? header->dim_count : 0; }
        std::span<const std::int32_t> dims() const noexcept { return header ? header->dims() : std::span<const std::int32_t>{}; }
        std::size_t total_count() const noexcept { return header ? header->total_count() : 0; }

        const T* data() const noexcept
        {
            return header ? static_cast<const T*>(header->raw_data()) : nullptr;
        }

        T* data() noexcept
        {
            return header ? static_cast<T*>(const_cast<void*>(header->raw_data())) : nullptr;
        }

        std::span<const T> as_span() const noexcept
        {
            const std::size_t n = total_count();
            return (header && n > 0) ? std::span<const T>{ data(), n } : std::span<const T>{};
        }

        std::span<T> as_mutable_span() noexcept
        {
            const std::size_t n = total_count();
            return (header && n > 0) ? std::span<T>{ data(), n } : std::span<T>{};
        }

        // Unchecked element access; ensure `i < total_count()` before calling.
        const T& operator[](std::size_t i) const noexcept { return data()[i]; }
        T& operator[](std::size_t i) noexcept { return data()[i]; }

        const T* begin() const noexcept { return empty() ? nullptr : data(); }
        const T* end() const noexcept   { return empty() ? nullptr : data() + total_count(); }
        T* begin() noexcept             { return empty() ? nullptr : data(); }
        T* end() noexcept               { return empty() ? nullptr : data() + total_count(); }
    };

    /*
     * Semantic wrapper tags.
     */

    // Distinguishes E-language dates (SDT_DATE_TIME / OLE DATE) from plain doubles.
    struct e_date
    {
        double value = 0.0;
    };

    // Marks a member as an E-language compound data type backed by a single MDATA_INF
    // (`m_pCompoundData` / `m_ppCompoundData`) instead of a flat nested aggregate that
    // consumes multiple consecutive argument slots.
    // Make sure T's layout matches E-language's 1-byte-packed struct layout.
    template <typename T>
    struct compound
    {
        T* ptr = nullptr;

        explicit operator bool() const noexcept { return ptr != nullptr; }
        T* get() const noexcept { return ptr; }
        T* operator->() const noexcept { return ptr; }
        T& operator*() const noexcept { return *ptr; }
    };

    // Marks a member as a pure AS_RECEIVE_VAR pass-by-reference parameter.
    // Per lib2.h, E-language only sets DT_IS_VAR for AS_RECEIVE_VAR_OR_OTHER arguments;
    // pure AS_RECEIVE_VAR arguments are always passed as pointers without that flag.
    // Use `var_ref<T>` (including `var_ref<e_array_header>`) to force pointer decoding.
    template <typename T>
    struct var_ref
    {
        T* ptr = nullptr;

        explicit operator bool() const noexcept { return ptr != nullptr; }
        T* get() const noexcept { return ptr; }
        T& value() const noexcept { return *ptr; }
        T& operator*() const noexcept { return *ptr; }
        T* operator->() const noexcept { return ptr; }
    };

    /*
     * Type traits and argument flag helpers.
     */

    // Counts pointer indirection levels: T -> 0, T* -> 1, T** -> 2, ...
    template <typename T> struct pointer_depth : std::integral_constant<std::size_t, 0> {};
    template <typename T> struct pointer_depth<T*> : std::integral_constant<std::size_t, 1 + pointer_depth<T>::value> {};
    template <typename T> inline constexpr std::size_t pointer_depth_v = pointer_depth<T>::value;

    template <typename T> struct is_e_array : std::false_type {};
    template <typename T> struct is_e_array<e_array<T>> : std::true_type {};
    template <typename T> inline constexpr bool is_e_array_v = is_e_array<T>::value;

    template <typename T> struct is_compound : std::false_type {};
    template <typename T> struct is_compound<compound<T>> : std::true_type {};
    template <typename T> inline constexpr bool is_compound_v = is_compound<T>::value;

    template <typename T> struct is_var_ref : std::false_type {};
    template <typename T> struct is_var_ref<var_ref<T>> : std::true_type {};
    template <typename T> inline constexpr bool is_var_ref_v = is_var_ref<T>::value;

    // True when the caller omitted an optional argument (_SDT_NULL == 0).
    inline bool is_null_arg(const mdata_inf& arg) noexcept { return arg.m_dtDataType == _SDT_NULL; }

    // True when DT_IS_VAR (0x20000000) is set.
    // Watch out: DT_IS_ARY shares the exact same bit value (0x20000000) and is mutually
    // exclusive with DT_IS_VAR. Only trust is_var_arg() on AS_RECEIVE_VAR_OR_OTHER params.
    inline bool is_var_arg(const mdata_inf& arg) noexcept  { return (arg.m_dtDataType & DT_IS_VAR) != 0; }

    // True when DT_IS_ARY (0x20000000) is set.
    // Only valid on AS_RECEIVE_VAR_OR_ARRAY or AS_RECEIVE_ALL_TYPE_DATA params.
    inline bool is_ary_arg(const mdata_inf& arg) noexcept  { return (arg.m_dtDataType & DT_IS_ARY) != 0; }

    // Leaf types always consume exactly one MDATA_INF slot.
    // Non-leaf aggregates are expanded recursively across consecutive slots.
    template <typename T>
    inline constexpr bool is_leaf_arg_v =
        std::is_arithmetic_v<T> ||
        std::is_enum_v<T> ||
        std::is_pointer_v<T> ||
        std::is_same_v<T, mdata_inf> ||
        std::is_same_v<T, e_bin> ||
        std::is_same_v<T, e_bin_header> ||
        std::is_same_v<T, e_array_header> ||
        std::is_same_v<T, e_date> ||
        std::is_same_v<T, std::string_view> ||
        std::is_same_v<T, STATMENT_CALL_DATA> ||
        std::is_same_v<T, MUNIT> ||
        is_e_array_v<T> ||
        is_compound_v<T> ||
        is_var_ref_v<T>;

    /*
     * Low-level MDATA_INF union slot extractors.
     */

    // Extracts the byte-set header pointer for both by-value and DT_IS_VAR SDT_BIN args.
    // Returns nullptr if the argument is omitted or points to a null byte set.
    inline const e_bin_header* get_bin_header(const mdata_inf& arg) noexcept
    {
        if (is_null_arg(arg)) return nullptr;
        const std::uint8_t* raw = is_var_arg(arg)
                                      ? (arg.m_ppBin ? *arg.m_ppBin : nullptr)
                                      : arg.m_pBin;
        return reinterpret_cast<const e_bin_header*>(raw);
    }

    // Extracts the array header pointer directly from `m_pAryData`.
    // Note: DT_IS_ARY and DT_IS_VAR share bit 0x20000000 in lib2.h, so checking
    // is_var_arg() here would wrongly treat `m_pAryData` as `m_ppAryData` and crash.
    // For pure AS_RECEIVE_VAR array variables, use `var_ref<e_array_header>` instead.
    inline const e_array_header* get_array_header(const mdata_inf& arg) noexcept
    {
        if (is_null_arg(arg)) return nullptr;
        return static_cast<const e_array_header*>(arg.m_pAryData);
    }

    // Reads the variable pointer from `mdata_inf` generically without restricting T to a
    // fixed list of integer/float aliases.
    // Shared by DT_IS_VAR arguments and explicit `var_ref<T>` (AS_RECEIVE_VAR) arguments.
    // Returns nullptr if the argument is omitted or the double-pointer slot holds null.
    template <typename T>
    T* read_var_pointer(mdata_inf& arg) noexcept
    {
        using P = std::remove_cv_t<T>;
        if (is_null_arg(arg)) return nullptr;

        // Text, byte sets, and arrays are stored through an extra pointer indirection
        // (`m_ppText`, `m_ppBin`, `m_ppAryData`) so the runtime can reallocate them.
        if constexpr (std::is_same_v<P, e_bin_header>)
            return arg.m_ppBin ? reinterpret_cast<T*>(*arg.m_ppBin) : nullptr;
        else if constexpr (std::is_same_v<P, e_array_header>)
            return arg.m_ppAryData ? reinterpret_cast<T*>(*arg.m_ppAryData) : nullptr;
        else if constexpr (std::is_same_v<P, char>)
            return arg.m_ppText ? reinterpret_cast<T*>(*arg.m_ppText) : nullptr;
        else
            // All other variable types (any scalar, enum, pointer, or compound struct)
            // share the union base address at offset 0 of `mdata_inf`.
            return static_cast<T*>(arg.m_pCompoundData);
    }

    /*
     * Compile-time aggregate arity and lvalue-reference field detection.
     * Uses `constexpr` (not `consteval`) for VS2019 v142 + C++20 compatibility.
     */

    // Converts to any lvalue reference; used to probe aggregate field counts even when
    // the struct contains non-const reference members like `int&`.
    struct any_lvalue { template <typename T> operator T&() const noexcept; };

    // Converts to any prvalue; fails to bind to non-const lvalue references (`T&`).
    struct any_rvalue { template <typename T> operator T() const noexcept; };

    // Returns sizeof...(Is) if T can be brace-initialized with that many lvalue probes, else 0.
    template <typename T, std::size_t... Is>
    constexpr std::size_t try_arity(std::index_sequence<Is...>)
    {
        if constexpr (requires { T{ ((void)Is, any_lvalue{})... }; })
            return sizeof...(Is);
        else
            return 0;
    }

    // Finds the exact number of fields in aggregate T (up to MaxN, defaulting to 16).
    // Raise N if you have a struct with more than 16 direct members.
    template <typename T, std::size_t N = 16>
    constexpr std::size_t aggregate_arity()
    {
        if constexpr (N == 0) return 0;
        else if constexpr (try_arity<T>(std::make_index_sequence<N>{}) == N) return N;
        else return aggregate_arity<T, N - 1>();
    }

    // Places `any_rvalue` at index I and `any_lvalue` at all other indices J != I.
    template <std::size_t I, std::size_t J>
    using probe_at = std::conditional_t<I == J, any_rvalue, any_lvalue>;

    // True when field I of aggregate T rejects an rvalue probe, which identifies a
    // non-const lvalue reference member (e.g. `int&`).
    // Limitation: `const T&` accepts an rvalue probe and cannot be detected here.
    template <typename T, std::size_t I, std::size_t... Js>
    constexpr bool is_lvalue_ref_field(std::index_sequence<Js...>) noexcept
    {
        return !requires { T{ probe_at<I, Js>{}... }; };
    }

    /*
     * Conversion proxies.
     * `ref_proxy` handles non-const lvalue reference members (`T&`).
     * `val_proxy` handles values, pointers, wrappers, and nested flat structs.
     * Note: brace initialization in C++17+ guarantees strict left-to-right
     * evaluation, so `idx` always advances in exact declaration order.
     */
    template <typename T>
    T parse_impl(pmdata_inf pArgInf, std::int32_t nArgCount, std::int32_t& idx) noexcept;

    // Binds a non-const lvalue reference member directly to the caller's variable
    // (when DT_IS_VAR is set) or to the underlying slot in `pArgInf` / header buffer.
    struct ref_proxy
    {
        pmdata_inf args;
        std::int32_t count;
        std::int32_t& idx;

        template <typename T>
        operator T&() const noexcept
        {
            using U = std::remove_cv_t<T>;
            // Bounds guard: prevents out-of-range reads when fewer arguments were passed
            // than the struct expects. Callers should still validate nArgCount and DT_IS_VAR.
            if (idx >= count)
            {
                static U fallback{};
                return fallback;
            }
            mdata_inf& arg = args[idx++];

            // In-place reference to an E-language byte-set header (zero-copy).
            if constexpr (std::is_same_v<U, e_bin_header>)
            {
                return *const_cast<e_bin_header*>(get_bin_header(arg));
            }
            // In-place reference to an E-language array header (zero-copy).
            else if constexpr (std::is_same_v<U, e_array_header>)
            {
                return *const_cast<e_array_header*>(get_array_header(arg));
            }
            // Pass-by-reference variable (AS_RECEIVE_VAR_OR_OTHER with DT_IS_VAR set).
            // Caller must guarantee the pointer is non-null before calling parse().
            else if (is_var_arg(arg))
            {
                return *read_var_pointer<U>(arg);
            }
            // Fallback for non-DT_IS_VAR arguments:
            //   - Inline value types (any arithmetic type, enum, pointer, e_date,
            //     STATMENT_CALL_DATA, MUNIT) live directly at offset 0 of `arg`.
            //   - Any other type (user-defined compound structs of any size) is stored
            //     out-of-line via `arg.m_pCompoundData`.
            else
            {
                if constexpr (std::is_arithmetic_v<U> || std::is_enum_v<U> || std::is_pointer_v<U> ||
                              std::is_same_v<U, e_date> || std::is_same_v<U, STATMENT_CALL_DATA> ||
                              std::is_same_v<U, MUNIT>)
                {
                    return *reinterpret_cast<U*>(&arg);
                }
                else
                {
                    return *static_cast<U*>(arg.m_pCompoundData);
                }
            }
        }
    };

    // Constructs values, pointers, semantic wrappers, and nested flat aggregates directly
    // by value (relying on C++17+ guaranteed copy elision with no scratch buffer).
    struct val_proxy
    {
        pmdata_inf args;
        std::int32_t count;
        std::int32_t& idx;

        template <typename T>
        operator T() const noexcept
        {
            using U = std::remove_cv_t<T>;

            // Flat nested aggregate: recursively consumes one slot per member.
            if constexpr (!is_leaf_arg_v<U> && std::is_aggregate_v<U>)
            {
                return parse_impl<U>(args, count, idx);
            }
            else
            {
                // Return default-initialized value when the caller passed fewer arguments.
                if (idx >= count) return U{};
                mdata_inf& arg = args[idx++];

                // Raw MDATA_INF pass-through (useful for _SDT_ALL arguments).
                if constexpr (std::is_same_v<U, mdata_inf>)
                {
                    return arg;
                }
                // Byte-set lightweight view (SDT_BIN).
                else if constexpr (std::is_same_v<U, e_bin>)
                {
                    auto* hdr = const_cast<e_bin_header*>(get_bin_header(arg));
                    return hdr ? e_bin{ hdr->data(), hdr->size } : e_bin{};
                }
                // Typed zero-copy array view (DT_IS_ARY).
                else if constexpr (is_e_array_v<U>)
                {
                    return U{ const_cast<e_array_header*>(get_array_header(arg)) };
                }
                // Compound data pointer wrapper (consumes a single MDATA_INF slot).
                else if constexpr (is_compound_v<U>)
                {
                    if (is_null_arg(arg)) return U{};
                    using Sub = std::remove_pointer_t<decltype(std::declval<U>().ptr)>;
                    void* raw = is_var_arg(arg)
                                    ? (arg.m_ppCompoundData ? *arg.m_ppCompoundData : nullptr)
                                    : arg.m_pCompoundData;
                    return U{ static_cast<Sub*>(raw) };
                }
                // Explicit AS_RECEIVE_VAR pointer wrapper (does not rely on DT_IS_VAR).
                else if constexpr (is_var_ref_v<U>)
                {
                    using Elem = std::remove_pointer_t<decltype(std::declval<U>().ptr)>;
                    return U{ read_var_pointer<Elem>(arg) };
                }
                // Date/time value (SDT_DATE_TIME / OLE DATE).
                else if constexpr (std::is_same_v<U, e_date>)
                {
                    return e_date{ arg.m_date };
                }
                // Re-entrant statement callback data (SDT_STATMENT).
                else if constexpr (std::is_same_v<U, STATMENT_CALL_DATA>)
                {
                    return is_var_arg(arg) && arg.m_pStatment ? *arg.m_pStatment : arg.m_statment;
                }
                // Window component or menu handle (MUNIT).
                else if constexpr (std::is_same_v<U, MUNIT>)
                {
                    return is_var_arg(arg) && arg.m_pUnit ? *arg.m_pUnit : arg.m_unit;
                }
                // Non-owning text view (SDT_TEXT); scans for the null terminator once.
                // Use `const char*` if you want to avoid even the strlen scan.
                else if constexpr (std::is_same_v<U, std::string_view>)
                {
                    const char* s = is_null_arg(arg) ? nullptr
                                  : is_var_arg(arg)  ? (arg.m_ppText ? *arg.m_ppText : nullptr)
                                                     : arg.m_pText;
                    return s ? std::string_view(s) : std::string_view{};
                }
                // Callback subroutine pointer (SDT_SUB_PTR).
                else if constexpr (std::is_pointer_v<U> && std::is_function_v<std::remove_pointer_t<U>>)
                {
                    if (is_null_arg(arg)) return nullptr;
                    const std::uint32_t adr = (is_var_arg(arg) && arg.m_pdwSubCodeAdr)
                                                  ? *arg.m_pdwSubCodeAdr
                                                  : arg.m_dwSubCodeAdr;
                    return reinterpret_cast<U>(static_cast<std::uintptr_t>(adr));
                }
                // Single- and multi-level data pointers (T*, T**, T***, ...).
                else if constexpr (std::is_pointer_v<U>)
                {
                    if (is_null_arg(arg)) return nullptr;
                    using P = std::remove_cv_t<std::remove_pointer_t<U>>;

                    if constexpr (pointer_depth_v<U> == 1)
                    {
                        if constexpr (std::is_same_v<P, e_bin_header>)
                            return const_cast<U>(reinterpret_cast<const U>(get_bin_header(arg)));
                        else if constexpr (std::is_same_v<P, e_array_header>)
                            return const_cast<U>(reinterpret_cast<const U>(get_array_header(arg)));
                        else if constexpr (std::is_same_v<P, char>)
                            return is_var_arg(arg) ? (arg.m_ppText ? *arg.m_ppText : nullptr) : arg.m_pText;
                        else if constexpr (std::is_same_v<P, STATMENT_CALL_DATA>)
                            return arg.m_pStatment;
                        else if constexpr (std::is_same_v<P, MUNIT>)
                            return arg.m_pUnit;
                        else if constexpr (std::is_same_v<P, void>)
                            return is_var_arg(arg) ? (arg.m_ppCompoundData ? *arg.m_ppCompoundData : nullptr) : arg.m_pCompoundData;
                        else if (is_var_arg(arg))
                            return read_var_pointer<std::remove_pointer_t<U>>(arg);
                        else
                            return reinterpret_cast<U>(arg.m_pCompoundData);
                    }
                    else
                    {
                        // Multi-level pointers (T**, T***, ...): MDATA_INF only has one level
                        // of typed pointer slots, so forward the raw address slot directly.
                        return reinterpret_cast<U>(is_var_arg(arg) ? arg.m_ppCompoundData : arg.m_pCompoundData);
                    }
                }
                // Scalar arithmetic types, bool (converted from 4-byte Win32 BOOL), and enums.
                else if constexpr (std::is_same_v<U, bool>)
                    return (is_var_arg(arg) && arg.m_pBool ? *arg.m_pBool : arg.m_bool) != 0;
                else if constexpr (std::is_same_v<U, std::int8_t> || std::is_same_v<U, std::uint8_t>)
                    return static_cast<U>(is_var_arg(arg) && arg.m_pByte ? *arg.m_pByte : arg.m_byte);
                else if constexpr (std::is_same_v<U, std::int16_t> || std::is_same_v<U, std::uint16_t>)
                    return static_cast<U>(is_var_arg(arg) && arg.m_pShort ? *arg.m_pShort : arg.m_short);
                else if constexpr (std::is_same_v<U, std::int32_t>)
                    return static_cast<U>(is_var_arg(arg) && arg.m_pInt ? *arg.m_pInt : arg.m_int);
                else if constexpr (std::is_same_v<U, std::uint32_t>)
                    return static_cast<U>(is_var_arg(arg) && arg.m_pUInt ? *arg.m_pUInt : arg.m_uint);
                else if constexpr (std::is_same_v<U, std::int64_t> || std::is_same_v<U, std::uint64_t>)
                    return static_cast<U>(is_var_arg(arg) && arg.m_pInt64 ? *arg.m_pInt64 : arg.m_int64);
                else if constexpr (std::is_same_v<U, float>)
                    return is_var_arg(arg) && arg.m_pFloat ? *arg.m_pFloat : arg.m_float;
                else if constexpr (std::is_same_v<U, double>)
                    return is_var_arg(arg) && arg.m_pDouble ? *arg.m_pDouble : arg.m_double;
                else if constexpr (std::is_enum_v<U>)
                    return static_cast<U>(is_var_arg(arg) && arg.m_pInt ? *arg.m_pInt : arg.m_int);
                else
                    return U{};
            }
        }
    };

    // Selects `ref_proxy` for non-const lvalue reference field I, and `val_proxy` otherwise.
    template <typename T, std::size_t I, std::size_t N>
    auto make_proxy(pmdata_inf args, std::int32_t count, std::int32_t& idx) noexcept
    {
        if constexpr (is_lvalue_ref_field<T, I>(std::make_index_sequence<N>{}))
            return ref_proxy{ args, count, idx };
        else
            return val_proxy{ args, count, idx };
    }

    // Brace-initializes aggregate T strictly left-to-right from the proxy pack.
    template <typename T, std::size_t... Is>
    T parse_fields(pmdata_inf args, std::int32_t count, std::int32_t& idx, std::index_sequence<Is...>) noexcept
    {
        return T{ make_proxy<T, Is, sizeof...(Is)>(args, count, idx)... };
    }

    // Recursive implementation helper shared by parse() and nested flat aggregates.
    template <typename T>
    T parse_impl(pmdata_inf args, std::int32_t count, std::int32_t& idx) noexcept
    {
        constexpr std::size_t N = aggregate_arity<T>();
        return parse_fields<T>(args, count, idx, std::make_index_sequence<N>{});
    }

    /*
     * Validation helper.
     * Walks aggregate `T` (including nested flat structs) in declaration order,
     * automatically computing each field's flat slot index in `arg_inf` without
     * hardcoded magic numbers (e.g. `pArgInf[7]`).
     * Uses `idx < 0` as a short-circuit failure state instead of carrying a separate
     * `bool& ok` flag through every recursive frame.
     */
    template <typename U>
    bool is_valid_ref_arg(mdata_inf& arg) noexcept
    {
        if constexpr (std::is_same_v<U, e_bin_header>)
            return get_bin_header(arg) != nullptr;
        else if constexpr (std::is_same_v<U, e_array_header>)
            return get_array_header(arg) != nullptr;
        else
            return is_var_arg(arg) && read_var_pointer<U>(arg) != nullptr;
    }

    template <typename T>
    T validate_impl(pmdata_inf args, std::int32_t count, std::int32_t& idx) noexcept;

    struct validate_ref_proxy
    {
        pmdata_inf args;
        std::int32_t count;
        std::int32_t& idx;

        template <typename T>
        operator T&() const noexcept
        {
            using U = std::remove_cv_t<T>;
            if (idx >= 0)
            {
                if (idx >= count || !is_valid_ref_arg<U>(args[idx]))
                    idx = -1; // Short-circuit remaining fields on first failure.
                else
                    ++idx;
            }
            static U dummy{};
            return dummy;
        }
    };

    struct validate_val_proxy
    {
        pmdata_inf args;
        std::int32_t count;
        std::int32_t& idx;

        template <typename T>
        operator T() const noexcept
        {
            using U = std::remove_cv_t<T>;
            if constexpr (!is_leaf_arg_v<U> && std::is_aggregate_v<U>)
                return validate_impl<U>(args, count, idx);
            else
            {
                if (idx >= 0) ++idx;
                return U{};
            }
        }
    };

    template <typename T, std::size_t I, std::size_t N>
    auto make_validate_proxy(pmdata_inf args, std::int32_t count, std::int32_t& idx) noexcept
    {
        if constexpr (is_lvalue_ref_field<T, I>(std::make_index_sequence<N>{}))
            return validate_ref_proxy{ args, count, idx };
        else
            return validate_val_proxy{ args, count, idx };
    }

    template <typename T, std::size_t... Is>
    T validate_fields(pmdata_inf args, std::int32_t count, std::int32_t& idx, std::index_sequence<Is...>) noexcept
    {
        return T{ make_validate_proxy<T, Is, sizeof...(Is)>(args, count, idx)... };
    }

    template <typename T>
    T validate_impl(pmdata_inf args, std::int32_t count, std::int32_t& idx) noexcept
    {
        constexpr std::size_t N = aggregate_arity<T>();
        return validate_fields<T>(args, count, idx, std::make_index_sequence<N>{});
    }

    // Returns true if `arg_inf` satisfies all reference-member requirements of `T`.
    template <typename T>
    bool validate(pmdata_inf arg_inf, std::int32_t arg_cnt) noexcept
    {
        if (!arg_inf || arg_cnt < 0) return false;
        std::int32_t idx = 0;
        (void)validate_impl<T>(arg_inf, arg_cnt, idx);
        return idx >= 0;
    }

    /*
     * Public entry point.
     * Binds E-language command arguments directly into aggregate `T`.
     * Watch out: call `e_bind::validate<T>(arg_inf, arg_cnt)` before calling parse()
     * if `T` contains non-const reference members.
     */
    template <typename T>
    T parse(pmdata_inf arg_inf, std::int32_t arg_cnt) noexcept
    {
        std::int32_t idx = 0;
        return parse_impl<T>(arg_inf, arg_cnt, idx);
    }
}

#endif // __E_LIBHIT_ARG_BIND_HPP__