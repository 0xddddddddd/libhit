#ifndef __HEX_BITMAP_BUFFER_HPP__
#define __HEX_BITMAP_BUFFER_HPP__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

template <std::size_t prepend_size = 8, std::size_t alignment_size = alignof(std::max_align_t)>
class basic_buffer
{
    static_assert(alignment_size > 0 && (alignment_size & (alignment_size - 1)) == 0,
                  "alignment_size must be a power of two");
    static constexpr std::size_t align_padding =
        (alignment_size <= alignof(std::max_align_t)) ? 0 : (alignment_size - 1);
public:
    using value_type = char;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using pointer = char*;
    using const_pointer = const char*;
    using iterator = char*;
    using const_iterator = const char*;

    static constexpr std::size_t cheap_prepend = prepend_size;
    static constexpr std::size_t initial_size = 1024;
    static constexpr std::size_t alignment = alignment_size;

    explicit basic_buffer(std::size_t initial_capacity = initial_size)
        : storage(align_padding + cheap_prepend + initial_capacity)
        , aligned_offset(compute_aligned_offset(storage.data()))
        , capacity_end(cheap_prepend + initial_capacity)
        , reader_index(cheap_prepend)
        , writer_index(cheap_prepend)
    {
        assert(align_padding + cheap_prepend + initial_capacity >= initial_capacity);
        assert(aligned_offset + capacity_end <= storage.size());
        assert(storage.empty() || (reinterpret_cast<std::uintptr_t>(storage.data() + aligned_offset) % alignment_size) == 0);
        assert(size() == 0);
        assert(writable_size() == initial_capacity);
        assert(prependable_size() == cheap_prepend);
    }

    basic_buffer(const basic_buffer& other)
        : storage(other.storage.size())
        , aligned_offset(compute_aligned_offset(storage.data()))
        , capacity_end(other.capacity_end)
        , reader_index(other.reader_index)
        , writer_index(other.writer_index)
    {
        assert(other.reader_index <= other.writer_index && other.writer_index <= other.capacity_end);
        assert(aligned_offset + capacity_end <= storage.size());
        assert(storage.empty() || (reinterpret_cast<std::uintptr_t>(storage.data() + aligned_offset) % alignment_size) == 0);

        std::size_t readable_count = other.size();
        if (readable_count > 0)
            std::memcpy(data(), other.data(), readable_count);

        assert(size() == readable_count);
    }

    basic_buffer& operator=(const basic_buffer& other)
    {
        if (this != &other) {
            basic_buffer temp(other);
            swap(temp);
        }
        return *this;
    }

    basic_buffer(basic_buffer&& other) noexcept
        : storage(std::move(other.storage))
        , aligned_offset(std::exchange(other.aligned_offset, 0))
        , capacity_end(std::exchange(other.capacity_end, 0))
        , reader_index(std::exchange(other.reader_index, 0))
        , writer_index(std::exchange(other.writer_index, 0))
    {
    }

    basic_buffer& operator=(basic_buffer&& other) noexcept
    {
        if (this != &other) {
            storage = std::move(other.storage);
            aligned_offset = std::exchange(other.aligned_offset, 0);
            capacity_end = std::exchange(other.capacity_end, 0);
            reader_index = std::exchange(other.reader_index, 0);
            writer_index = std::exchange(other.writer_index, 0);
        }
        return *this;
    }
    ~basic_buffer() = default;

    void swap(basic_buffer& other) noexcept
    {
        storage.swap(other.storage);
        std::swap(aligned_offset, other.aligned_offset);
        std::swap(capacity_end, other.capacity_end);
        std::swap(reader_index, other.reader_index);
        std::swap(writer_index, other.writer_index);
    }

    friend void swap(basic_buffer& lhs, basic_buffer& rhs) noexcept
    {
        lhs.swap(rhs);
    }

    // Readable region (STL container interface)
    pointer data() noexcept
    {
        assert(aligned_offset + reader_index <= storage.size());
        return storage.data() + aligned_offset + reader_index;
    }

    const_pointer data() const noexcept
    {
        assert(aligned_offset + reader_index <= storage.size());
        return storage.data() + aligned_offset + reader_index;
    }

    size_type size() const noexcept
    {
        assert(reader_index <= writer_index);
        return writer_index - reader_index;
    }

    bool empty() const noexcept
    {
        assert(reader_index <= writer_index);
        return reader_index == writer_index;
    }

    size_type capacity() const noexcept
    {
        return storage.capacity();
    }

    iterator begin() noexcept { return data(); }
    const_iterator begin() const noexcept { return data(); }
    const_iterator cbegin() const noexcept { return data(); }

    iterator end() noexcept { return write_data(); }
    const_iterator end() const noexcept { return write_data(); }
    const_iterator cend() const noexcept { return write_data(); }

    std::string_view view() const noexcept
    {
        return std::string_view(data(), size());
    }

    // Writable & prependable region
    pointer write_data() noexcept
    {
        assert(aligned_offset + writer_index <= storage.size());
        return storage.data() + aligned_offset + writer_index;
    }

    const_pointer write_data() const noexcept
    {
        assert(aligned_offset + writer_index <= storage.size());
        return storage.data() + aligned_offset + writer_index;
    }

    size_type writable_size() const noexcept
    {
        assert(writer_index <= capacity_end);
        return capacity_end - writer_index;
    }

    size_type prependable_size() const noexcept
    {
        assert(reader_index <= capacity_end);
        return reader_index;
    }

    void reserve_writable(size_type length)
    {
        if (writable_size() < length)
            grow_or_compact(length);
        assert(writable_size() >= length);
    }

    void commit(size_type length) noexcept
    {
        assert(length <= writable_size());
        writer_index += length;
        assert(writer_index <= capacity_end);
    }

    void remove_suffix(size_type length) noexcept
    {
        assert(length <= size());
        writer_index -= length;
        assert(reader_index <= writer_index);
    }

    // Consuming & clearing
    void clear() noexcept
    {
        size_type reset_index = std::min(cheap_prepend, capacity_end);
        reader_index = reset_index;
        writer_index = reset_index;
        assert(empty());
    }

    void consume(size_type length) noexcept
    {
        assert(length <= size());
        if (length < size())
            reader_index += length;
        else
            clear();
        assert(reader_index <= writer_index);
    }

    void consume_until(const_pointer end_pos) noexcept
    {
        assert(data() <= end_pos);
        assert(end_pos <= write_data());
        consume(static_cast<size_type>(end_pos - data()));
    }

    std::string consume_string()
    {
        return consume_string(size());
    }

    std::string consume_string(size_type length)
    {
        assert(length <= size());
        std::string result(data(), length);
        consume(length);
        return result;
    }

    // Appending & prepending raw bytes
    void append(std::string_view text)
    {
        append(text.data(), text.size());
    }

    void append(const_pointer source, size_type length)
    {
        if (length == 0)
            return;

        assert(source != nullptr);
        assert(storage.empty() ||
               std::less_equal<const_pointer>{}(source + length, storage.data()) ||
               std::less_equal<const_pointer>{}(storage.data() + storage.size(), source));

        reserve_writable(length);
        std::copy_n(source, length, write_data());
        commit(length);
    }

    void append(const void* source, size_type length)
    {
        append(static_cast<const_pointer>(source), length);
    }

    void prepend(const void* source, size_type length) noexcept
    {
        assert(length <= prependable_size());
        if (length == 0)
            return;

        assert(source != nullptr);
        const char* bytes = static_cast<const char*>(source);
        assert(std::less_equal<const_pointer>{}(bytes + length, storage.data()) ||
               std::less_equal<const_pointer>{}(storage.data() + storage.size(), bytes));

        reader_index -= length;
        std::copy_n(bytes, length, data());
    }

    void shrink_to_fit(size_type reserve_bytes = 0)
    {
        basic_buffer other(size() + reserve_bytes);
        other.append(view());
        swap(other);
        assert(writable_size() >= reserve_bytes);
    }
private:
    static size_type compute_aligned_offset(const_pointer raw_ptr) noexcept
    {
        if constexpr (align_padding == 0) {
            (void)raw_ptr;
            return 0;
        } else {
            std::uintptr_t address = reinterpret_cast<std::uintptr_t>(raw_ptr);
            size_type offset = (alignment_size - (address & (alignment_size - 1))) & (alignment_size - 1);
            assert(offset < alignment_size);
            return offset;
        }
    }

    void grow_or_compact(size_type length)
    {
        assert(writable_size() < length);

        if (writable_size() + prependable_size() < length + cheap_prepend) {
            shrink_to_fit(length);
            return;
        }

        assert(cheap_prepend <= reader_index);
        size_type readable_count = size();
        assert(aligned_offset + cheap_prepend + readable_count <= storage.size());
        if (reader_index > cheap_prepend && readable_count > 0)
            std::memmove(storage.data() + aligned_offset + cheap_prepend, data(), readable_count);

        reader_index = cheap_prepend;
        writer_index = cheap_prepend + readable_count;
        assert(size() == readable_count);
        assert(writable_size() >= length);
    }
private:
    std::vector<char> storage;
    size_type         aligned_offset;
    size_type         capacity_end;
    size_type         reader_index;
    size_type         writer_index;
};

/// Unaligned buffer (cheap_prepend = 8, standard alignment).
using unaligned_buffer = basic_buffer<8, alignof(std::max_align_t)>;

/// 4096-byte aligned buffer for Direct I/O (cheap_prepend = 0).
using aligned_buffer = basic_buffer<0, 4096>;

#endif