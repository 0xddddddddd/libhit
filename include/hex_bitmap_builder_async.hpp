#ifndef __HEX_BITMAP_BUILDER_ASYNC_HPP__
#define __HEX_BITMAP_BUILDER_ASYNC_HPP__

#if defined(_MSC_VER) && (_MSC_VER >= 1200)
#   pragma once
#endif

#if !defined(__has_include) || !__has_include(<asio.hpp>)
#   error "requires Standalone Asio (<asio.hpp>) on the include path."
#endif

#ifndef ASIO_STANDALONE
#   define ASIO_STANDALONE
#endif

#ifdef _WIN32
#   ifndef _WIN32_WINNT
#       define _WIN32_WINNT 0x0A00
#   endif
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#endif

#include <asio.hpp>

#if !defined(ASIO_HAS_FILE)
#   error "requires Asio async file support (Windows IOCP or Linux io_uring with ASIO_HAS_IO_URING)."
#endif

#if !defined(ASIO_HAS_CO_AWAIT)
#   error "requires C++20 coroutine support (ASIO_HAS_CO_AWAIT)."
#endif

#include <asio/co_spawn.hpp>
#include <asio/deferred.hpp>
#include <asio/detached.hpp>
#ifdef _MSC_VER
#   pragma warning(push)
#   pragma warning(disable: 4267)
#endif
#include <asio/experimental/parallel_group.hpp>
#ifdef _MSC_VER
#   pragma warning(pop)
#endif
#include <asio/io_context.hpp>
#include <asio/random_access_file.hpp>
#include <asio/read_at.hpp>
#include <asio/use_awaitable.hpp>
#include <asio/write_at.hpp>

#ifdef _WIN32
#   include <windows.h>
#   include <winioctl.h>
#else
#   include <cerrno>
#   include <fcntl.h>
#   include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <hex_bitmap_buffer.hpp>
#include <hex_bitmap_builder.hpp>

#ifdef _WIN32
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#endif

enum class direct_open_mode
{
    create_write,
    open_write,
};

// Opens `file_path` for unbuffered asynchronous direct I/O and attaches the native
// handle to `file`. Returns `false` on success, `true` on failure. Callers must ensure
// write offsets and lengths are sector-aligned (typically 4 KiB). Both sharing flags are
// enabled on Windows so each coroutine can open its own independent handle without a strand.
template <typename F>
inline bool open_direct_file(F& file,
                             const std::filesystem::path& file_path,
                             direct_open_mode open_mode,
                             asio::error_code& error_code)
{
#ifdef _WIN32
    DWORD creation_disposition = (open_mode == direct_open_mode::create_write)
        ? CREATE_ALWAYS
        : OPEN_EXISTING;
    // FILE_FLAG_OVERLAPPED enables IOCP async I/O; FILE_FLAG_NO_BUFFERING bypasses
    // the Windows cache manager to avoid polluting RAM on multi-GiB writes.
    DWORD file_flags = FILE_ATTRIBUTE_NORMAL
        | FILE_FLAG_OVERLAPPED
        | FILE_FLAG_NO_BUFFERING;

    HANDLE native_handle = ::CreateFileW(
        file_path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        creation_disposition,
        file_flags,
        nullptr);
    if (native_handle == INVALID_HANDLE_VALUE) {
        error_code.assign(static_cast<int>(::GetLastError()), asio::error::get_system_category());
        return true;
    }

    // Ownership transfers to `file` only on success; close manually if assign fails.
    file.assign(native_handle, error_code);
    if (error_code) {
        ::CloseHandle(native_handle);
        return true;
    }
    return false;
#else
    auto utf8_raw = file_path.u8string();
    std::string utf8_path(reinterpret_cast<const char*>(utf8_raw.data()), utf8_raw.size());

    int open_flags = O_WRONLY;
    if (open_mode == direct_open_mode::create_write)
        open_flags |= O_CREAT | O_TRUNC;
#   ifdef O_DIRECT
    open_flags |= O_DIRECT;
#   endif

    int file_descriptor = ::open(utf8_path.c_str(), open_flags, 0644);
    if (file_descriptor < 0) {
        error_code.assign(errno, asio::error::get_system_category());
        return true;
    }

    // macOS / BSD fallback when O_DIRECT is unavailable: disable page-cache buffering.
#   if !defined(O_DIRECT) && defined(F_NOCACHE)
    ::fcntl(file_descriptor, F_NOCACHE, 1);
#   endif

    file.assign(file_descriptor, error_code);
    if (error_code) {
        ::close(file_descriptor);
        return true;
    }
    return false;
#endif
}

// Opens `file_path` for cached asynchronous sequential reads and attaches the native
// handle to `file`. Returns `false` on success, `true` on failure. Deliberately keeps OS
// page-cache buffering enabled so arbitrary slice sizes (including the +1 cross-page
// lookahead byte and unaligned tails) can be read without sector-alignment constraints
// or full-file mmap/TLB teardown overhead.
template <typename F>
inline bool open_async_read_file(F& file,
                                 const std::filesystem::path& file_path,
                                 asio::error_code& error_code)
{
#ifdef _WIN32
    DWORD file_flags = FILE_ATTRIBUTE_NORMAL
        | FILE_FLAG_OVERLAPPED
        | FILE_FLAG_SEQUENTIAL_SCAN;

    HANDLE native_handle = ::CreateFileW(
        file_path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        file_flags,
        nullptr);
    if (native_handle == INVALID_HANDLE_VALUE) {
        error_code.assign(static_cast<int>(::GetLastError()), asio::error::get_system_category());
        return true;
    }

    file.assign(native_handle, error_code);
    if (error_code) {
        ::CloseHandle(native_handle);
        return true;
    }
    return false;
#else
    auto utf8_raw = file_path.u8string();
    std::string utf8_path(reinterpret_cast<const char*>(utf8_raw.data()), utf8_raw.size());

    int file_descriptor = ::open(utf8_path.c_str(), O_RDONLY);
    if (file_descriptor < 0) {
        error_code.assign(errno, asio::error::get_system_category());
        return true;
    }

#   ifdef POSIX_FADV_SEQUENTIAL
    ::posix_fadvise(file_descriptor, 0, 0, POSIX_FADV_SEQUENTIAL);
#   endif

    file.assign(file_descriptor, error_code);
    if (error_code) {
        ::close(file_descriptor);
        return true;
    }
    return false;
#endif
}

// Prepares a newly created file for out-of-order concurrent writes without admin privileges.
// Returns `false` on success, `true` on failure.
// On Windows (NTFS/ReFS), marking the empty file sparse BEFORE extending EOF turns
// [0, byte_count) into a sparse range; otherwise, writing at high offsets forces NTFS
// to synchronously zero-fill all skipped bytes below the write offset (doubling disk I/O
// and serializing writers). On Linux, fallocate reserves unwritten extents with no zero-fill.
inline bool try_prealloc_fast(asio::random_access_file& file, std::uint64_t byte_count) noexcept
{
#ifdef _WIN32
    HANDLE native_handle = file.native_handle();

    // `native_handle` was opened with FILE_FLAG_OVERLAPPED and bound to Asio's IOCP:
    // DeviceIoControl requires a non-null OVERLAPPED, and setting the low-order bit of
    // hEvent prevents Windows from posting the completion packet to Asio's IOCP.
    HANDLE sync_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (sync_event == nullptr)
        return true;

    OVERLAPPED overlapped{};
    overlapped.hEvent = reinterpret_cast<HANDLE>(
        reinterpret_cast<std::uintptr_t>(sync_event) | 1u);

    DWORD bytes = 0;
    BOOL sparse_ok = ::DeviceIoControl(
        native_handle,
        FSCTL_SET_SPARSE,
        nullptr, 0,
        nullptr, 0,
        &bytes,
        &overlapped);
    if (!sparse_ok && ::GetLastError() == ERROR_IO_PENDING)
        sparse_ok = ::GetOverlappedResult(native_handle, &overlapped, &bytes, TRUE);

    ::CloseHandle(sync_event);
    if (!sparse_ok)
        return true;

    FILE_END_OF_FILE_INFO eof{};
    eof.EndOfFile.QuadPart = static_cast<LONGLONG>(byte_count);
    return ::SetFileInformationByHandle(native_handle, FileEndOfFileInfo, &eof, sizeof(FILE_END_OF_FILE_INFO)) == 0;
#elif defined(__linux__)
    return ::fallocate(file.native_handle(), 0, 0, static_cast<off_t>(byte_count)) != 0;
#else
    (void)file;
    (void)byte_count;
    return true;
#endif
}

namespace details
{
    struct memory_builder_tag {};
    struct file_builder_tag {};

    template <typename T>
    struct builder_traits;

    template <>
    struct builder_traits<memory_builder_tag>
    {
        struct worker_ctx {};

        struct context
        {
            void* data;
            std::size_t size;
        };

        static context prepare(void* data, std::size_t size) noexcept
        {
            return context{ data, size };
        }

        static bool valid(const context& ctx) noexcept
        {
            return ctx.data != nullptr && ctx.size > 0;
        }

        static asio::awaitable<std::size_t> build_tile(context& ctx,
                                                       std::size_t,
                                                       std::size_t word_begin,
                                                       std::size_t word_count,
                                                       void* out_data,
                                                       std::size_t out_cap,
                                                       build_scratch& ref_scratch,
                                                       std::size_t page_size,
                                                       simd_mode simd)
        {
            co_return bitmap_compiler::build_block(ctx.data,
                                                   ctx.size,
                                                   word_begin,
                                                   word_count,
                                                   out_data,
                                                   out_cap,
                                                   ref_scratch,
                                                   page_size,
                                                   simd);
        }

        static asio::awaitable<void> build_block_headers(context& ctx,
                                                         std::size_t page_size,
                                                         std::vector<block_header>& ref_out)
        {
            try_pe_block_headers(ctx.data, ctx.size, page_size, ref_out);
            co_return;
        }
    };

    template <>
    struct builder_traits<file_builder_tag>
    {
        struct worker_ctx
        {
            asio::random_access_file        fp;
            std::unique_ptr<std::uint8_t[]> slice_buffer;
        };

        struct context
        {
            std::filesystem::path   path;
            std::size_t             size;
            std::vector<worker_ctx> workers;
        };

        // Pre-opens `count` cached input handles and allocates one reusable tile
        // slice buffer (+1 cross-page lookahead byte) per worker. Returns an empty
        // context (`workers.empty()`) if any handle fails to open.
        static context prepare(asio::io_context& io_ctx,
                               std::filesystem::path path,
                               std::size_t size,
                               std::size_t count,
                               std::size_t page_size)
        {
            context ctx{ std::move(path), size,{} };
            std::size_t max_slice = tile_words * 64 * page_size + 1;

            for (std::size_t i = 0; i < count; ++i)
            {
                worker_ctx w{
                    asio::random_access_file(io_ctx),
                    std::make_unique_for_overwrite<std::uint8_t[]>(max_slice)
                };
                asio::error_code ec;
                if (open_async_read_file(w.fp, ctx.path, ec))
                    return context{};
                ctx.workers.push_back(std::move(w));
            }

            return ctx;
        }

        static bool valid(const context& ctx) noexcept
        {
            return !ctx.workers.empty();
        }

        static std::size_t calc_inflight_tasks(const bitmap_plan& plan,
                                               std::size_t requested_threads,
                                               std::size_t queue_depth) noexcept
        {
            std::size_t hardware_threads = std::thread::hardware_concurrency();
            std::size_t fallback_threads = hardware_threads ? hardware_threads : 1;
            std::size_t desired_threads = requested_threads ? requested_threads : fallback_threads;

            std::size_t max_words = std::max<std::size_t>(1, plan.total_words);
            std::size_t worker_threads = std::min(std::max<std::size_t>(1, desired_threads), max_words);
            std::size_t total_tasks = (plan.total_words + tile_words - 1) / tile_words;

            // Target (worker_threads + queue_depth) in-flight coroutines so CPU-bound block
            // building overlaps with suspended NVMe writes without starving either side.
            // Cap at 4 on 32-bit builds to stay within virtual address space (each coroutine
            // holds a 32 MiB aligned staging buffer).
            std::size_t desired_inflight = worker_threads + std::max<std::size_t>(1, queue_depth);
            std::size_t max_inflight = (sizeof(void*) == 4)
                ? 4
                : std::max<std::size_t>(16, desired_inflight);
            return std::max<std::size_t>(
                1, std::min(total_tasks, std::min(desired_inflight, max_inflight)));
        }

        static asio::awaitable<std::size_t> build_tile(context& ctx,
                                                       std::size_t worker_idx,
                                                       std::size_t word_begin,
                                                       std::size_t word_count,
                                                       void* out_data,
                                                       std::size_t out_cap,
                                                       build_scratch& ref_scratch,
                                                       std::size_t page_size,
                                                       simd_mode simd)
        {
            if (worker_idx >= ctx.workers.size())
                co_return 0;

            worker_ctx& w = ctx.workers[worker_idx];
            std::uint64_t slice_offset =
                static_cast<std::uint64_t>(word_begin) * 64ULL * page_size;
            std::uint64_t slice_bytes =
                static_cast<std::uint64_t>(word_count) * 64ULL * page_size;
            std::size_t want_bytes = static_cast<std::size_t>(std::min<std::uint64_t>(
                slice_bytes + 1ULL,
                static_cast<std::uint64_t>(ctx.size) - slice_offset));

            try
            {
                std::size_t read_bytes = co_await asio::async_read_at(
                    w.fp,
                    slice_offset,
                    asio::buffer(w.slice_buffer.get(), want_bytes),
                    asio::use_awaitable);
                if (read_bytes != want_bytes)
                    co_return 0;
            }
            catch (const std::exception&)
            {
                co_return 0;
            }

            co_return bitmap_compiler::build_block_slice(w.slice_buffer.get(),
                                                         want_bytes,
                                                         slice_offset,
                                                         word_count,
                                                         out_data,
                                                         out_cap,
                                                         ref_scratch,
                                                         page_size,
                                                         simd);
        }

        static asio::awaitable<void> build_block_headers(context& ctx,
                                                         std::size_t page_size,
                                                         std::vector<block_header>& ref_out)
        {
            if (ctx.workers.empty() || !ctx.workers[0].fp.is_open())
                co_return;

            std::size_t prefix_len = std::min<std::size_t>(ctx.size, 64u * 1024u);
            std::size_t aligned_prefix = static_cast<std::size_t>(
                HEXBITMAP_ALIGN_UP(prefix_len, HEXBITMAP_SECTION_ALIGN));
            aligned_buffer prefix_buf(aligned_prefix);

            try
            {
                std::size_t n = co_await ctx.workers[0].fp.async_read_some_at(
                    0,
                    asio::buffer(prefix_buf.write_data(), aligned_prefix),
                    asio::use_awaitable);
                if (n >= sizeof(dos_header))
                    try_pe_block_headers(prefix_buf.data(), std::min(n, prefix_len),
                                         page_size, ref_out);
            }
            catch (const std::exception&)
            {
                // Non-fatal: omit block_headers if prefix read fails (e.g., short EOF on direct I/O).
            }
        }
    };

    template <typename T>
    struct generic_builder
    {
        using traits = builder_traits<T>;
        using context = typename traits::context;

        template <typename... Args>
        static context prepare(Args&&... args)
        {
            return traits::prepare(std::forward<Args>(args)...);
        }

        static bool valid(const context& ctx) noexcept
        {
            return traits::valid(ctx);
        }

        static asio::awaitable<std::size_t> build_tile(context& ctx,
                                                       std::size_t worker_idx,
                                                       std::size_t word_begin,
                                                       std::size_t word_count,
                                                       void* out_data,
                                                       std::size_t out_cap,
                                                       build_scratch& ref_scratch,
                                                       std::size_t page_size,
                                                       simd_mode simd)
        {
            return traits::build_tile(ctx, worker_idx, word_begin, word_count,
                                      out_data, out_cap, ref_scratch, page_size, simd);
        }

        static asio::awaitable<void> build_block_headers(context& ctx,
                                                         std::size_t page_size,
                                                         std::vector<block_header>& ref_out)
        {
            return traits::build_block_headers(ctx, page_size, ref_out);
        }
    };
}

enum class builder_mode
{
    memory,
    file,
};

using bitmap_progress_callback = std::function<void(std::uint64_t completed_bytes, std::uint64_t total_bytes)>;

template <typename Tag>
class bitmap_workflow
{
public:
    using tag_type = Tag;
    using builder = details::generic_builder<Tag>;
    using context = typename builder::context;
    using progress_callback = bitmap_progress_callback;

    explicit bitmap_workflow(asio::io_context& context)
        : io_context(context)
        , hit_path()
        , bitmap_plan{}
        , inflight_tasks(8)
        , has_failed(false)
        , on_progress()
        , progress_mutex()
        , completed_bytes(0)
    {
    }

    bitmap_workflow(const bitmap_workflow&) = delete;
    bitmap_workflow& operator=(const bitmap_workflow&) = delete;

    void set_progress(progress_callback callback) noexcept
    {
        on_progress = std::move(callback);
    }

    // Returns `false` on success, `true` on failure.
    bool init(const std::filesystem::path& hit_path,
              std::size_t input_size,
              std::size_t page_size = 4096,
              std::size_t requested_threads = 0,
              std::size_t queue_depth = 8)
    {
        if (!details::make_plan(input_size, page_size, bitmap_plan))
            return true;

        has_failed.store(false, std::memory_order_relaxed);
        this->hit_path = hit_path;
        inflight_tasks = details::builder_traits<details::file_builder_tag>::calc_inflight_tasks(
            bitmap_plan, requested_threads, queue_depth);

        return build_file_hdr();
    }

    // Launches a single orchestrator coroutine (`build_task_all`) that fans out `inflight_tasks`
    // parallel worker coroutines, waits for all of them to finish, and writes the final
    // aggregated `counts[65536]` directory back to offset HEXBITMAP_DIRECTORY_OFFSET.
    void start(context ctx,
               simd_mode simd = simd_mode::auto_select,
               progress_callback progress = {})
    {
        if (progress)
            on_progress = std::move(progress);

        completed_bytes = HEXBITMAP_HEADER_AND_COUNTS;

        if (!builder::valid(ctx)) {
            has_failed.store(true, std::memory_order_release);
            return;
        }

        asio::co_spawn(io_context,
                       build_task_all(std::move(ctx), simd),
                       asio::detached);
    }

    // Coroutine entry point for non-blocking stateless callers that already drive
    // `io_context`: awaits all workers + counts directory writeback and returns
    // `false` on success, `true` on failure.
    asio::awaitable<bool> build_async(context ctx,
                                      simd_mode simd = simd_mode::auto_select,
                                      progress_callback progress = {})
    {
        if (progress)
            on_progress = std::move(progress);

        completed_bytes = HEXBITMAP_HEADER_AND_COUNTS;

        if (!builder::valid(ctx)) {
            has_failed.store(true, std::memory_order_release);
            co_return true;
        }

        co_return co_await build_task_all(std::move(ctx), simd);
    }

    std::size_t inflight() const noexcept { return inflight_tasks; }

    bool failed() const noexcept { return has_failed.load(std::memory_order_acquire); }
    std::uint64_t file_bytes() const noexcept { return bitmap_plan.file_bytes; }

private:
    bool build_file_hdr()
    {
        // Reuse an existing file of the exact target size whenever possible: on NTFS its
        // Valid Data Length (VDL) is already at EOF, allowing full-speed unprivileged
        // direct-I/O overwrites with no cluster allocation or zero-filling overhead.
        std::error_code ec;
        bool existing =
            std::filesystem::exists(hit_path, ec) &&
            !ec &&
            std::filesystem::file_size(hit_path, ec) == bitmap_plan.file_bytes &&
            !ec;

        asio::random_access_file fp(io_context);
        direct_open_mode open_mode = existing ? direct_open_mode::open_write : direct_open_mode::create_write;

        if (open_direct_file(fp, hit_path, open_mode, ec))
            return true;

        if (!existing)
            try_prealloc_fast(fp, bitmap_plan.file_bytes);

        // `header_buffer` is zero-initialized to HEXBITMAP_HEADER_AND_COUNTS (0x41000,
        // 4 KiB-aligned). After appending the 128-byte header, committing the remaining
        // zeroed bytes writes the reserved counts gap in a single sector-aligned transfer.
        aligned_buffer header_buffer(HEXBITMAP_HEADER_AND_COUNTS);
        header_buffer.append(&bitmap_plan.hdr, sizeof(details::file_header));
        header_buffer.commit(header_buffer.writable_size());

        try
        {
            return fp.write_some_at(0,
                                    asio::buffer(header_buffer.data(), header_buffer.size())) == 0;
        }
        catch (const std::exception&)
        {
            fp.close();
        }

        return true;
    }

    asio::awaitable<bool> build_task_all(context ctx,
                                         simd_mode simd)
    {
        std::size_t total_tasks = (bitmap_plan.total_words + details::tile_words - 1) / details::tile_words;
        if (total_tasks == 0 || inflight_tasks == 0)
            co_return true;

        // Pre-open all output direct-I/O handles before launching writes so concurrent
        // CreateFileW/CloseHandle calls do not contend on the NTFS FCB lock while large
        // unbuffered writes are in flight. Populate the vector completely before taking
        // element references so reallocation cannot invalidate them.
        std::vector<asio::random_access_file> worker_files;
        {
            for (std::size_t i = 0; i < inflight_tasks; ++i)
            {
                asio::error_code ec;
                worker_files.emplace_back(io_context);
                {
                    if (open_direct_file(worker_files.back(), hit_path, direct_open_mode::open_write, ec))
                    {
                        has_failed.store(true, std::memory_order_release);
                        co_return true;
                    }
                }
            }
        }

        // `ctx`, `worker_files`, `worker_counts`, and `tile_summaries` live in this
        // coroutine frame until `make_parallel_group` finishes, so each child coroutine
        // safely uses its own handles, histogram slot, and disjoint per-tile summary slice
        // with zero locking.
        std::vector<std::vector<std::uint32_t>> worker_counts(inflight_tasks);
        std::vector<std::uint8_t> tile_summaries(
            bitmap_plan.summary_words ? (total_tasks * details::buckets) : 0);
        std::uint8_t* tile_summaries_ptr = tile_summaries.empty() ? nullptr : tile_summaries.data();

        // Require `blocking.never` so `make_parallel_group` queues every child
        // coroutine onto `io_context` instead of running their first tile serially
        // inline via `asio::dispatch` on this thread.
        auto async_exec = asio::require(io_context.get_executor(), asio::execution::blocking.never);

        using deferred_op = decltype(asio::co_spawn(
            async_exec,
            build_run_range(ctx, 0, 0, 0, simd, worker_files[0], worker_counts[0], tile_summaries_ptr),
            asio::deferred));

        std::vector<deferred_op> ops;

        for (std::size_t i = 0; i < inflight_tasks; ++i)
        {
            std::size_t task_begin = total_tasks * i / inflight_tasks;
            std::size_t task_end = total_tasks * (i + 1) / inflight_tasks;
            if (task_begin >= task_end)
                continue;

            ops.push_back(asio::co_spawn(
                async_exec,
                build_run_range(ctx, i, task_begin, task_end, simd,
                                worker_files[i], worker_counts[i], tile_summaries_ptr),
                asio::deferred));
        }

        if (ops.empty())
            co_return true;

        // Suspend until every worker coroutine has exited (normally or via exception).
        try
        {
#ifdef _MSC_VER
#   pragma warning(push)
#   pragma warning(disable: 4267) // Suppress upstream Asio ranged_parallel_group size_t -> unsigned int warning on x64.
#endif
            co_await asio::experimental::make_parallel_group(std::move(ops))
                .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
#ifdef _MSC_VER
#   pragma warning(pop)
#endif
        }
        catch (const std::exception&)
        {

        }

        if (has_failed.load(std::memory_order_acquire))
            co_return true;

        // Pack and write the optional level-2 64B-block summary bitmap after payload.
        if (bitmap_plan.summary_words > 0)
            co_await build_task_summary(worker_files[0], tile_summaries, total_tasks);

        if (has_failed.load(std::memory_order_acquire))
            co_return true;

        // Reduce per-worker 2-gram histograms into the single 256 KiB directory table
        // and reuse `worker_files[0]` to write it back before closing all handles together.
        std::vector<std::uint32_t> total_counts(details::buckets, 0);
        {
            for (const auto& local_counts : worker_counts)
            {
                if (local_counts.size() < details::buckets)
                    continue;

                for (std::size_t k = 0; k < details::buckets; ++k)
                    total_counts[k] += local_counts[k];
            }

            co_await build_task_counts_dir(worker_files[0], total_counts);
        }

        if (has_failed.load(std::memory_order_acquire))
            co_return true;

        // Embed optional flat PE32/PE32+ block_header[] table at 4 KiB-aligned tail.
        std::vector<details::block_header> block_headers;
        co_await builder::build_block_headers(ctx, bitmap_plan.ctx.page_size, block_headers);

        if (!block_headers.empty())
            co_await build_task_block_headers(worker_files[0], block_headers);

        co_return failed();
    }

    // Writes the optional flat block_header[] table at a 4 KiB-aligned offset
    // after payload (+ summary) and updates file_header.
    asio::awaitable<void> build_task_block_headers(asio::random_access_file& fp,
                                                   const std::vector<details::block_header>& block_headers)
    {
        std::uint64_t meta_end = bitmap_plan.hdr.payload_offset +
            bitmap_plan.payload_bytes +
            bitmap_plan.summary_bytes;
        std::uint64_t bh_off = HEXBITMAP_ALIGN_UP(meta_end, HEXBITMAP_SECTION_ALIGN);
        std::size_t raw_bh_bytes = block_headers.size() * sizeof(details::block_header);
        std::size_t aligned_bh_bytes = static_cast<std::size_t>(
            HEXBITMAP_ALIGN_UP(raw_bh_bytes, HEXBITMAP_SECTION_ALIGN));

        aligned_buffer bh_buf(aligned_bh_bytes);
        bh_buf.append(block_headers.data(), raw_bh_bytes);
        bh_buf.commit(bh_buf.writable_size());

        bitmap_plan.hdr.flags |= details::flag_block_headers;
        bitmap_plan.hdr.block_headers_offset = bh_off;
        bitmap_plan.hdr.block_headers_count = static_cast<std::uint64_t>(block_headers.size());

        aligned_buffer hdr_buf(static_cast<std::size_t>(HEXBITMAP_SECTION_ALIGN));
        hdr_buf.append(&bitmap_plan.hdr, sizeof(details::file_header));
        hdr_buf.commit(hdr_buf.writable_size());

        try
        {
            co_await asio::async_write_at(
                fp, bh_off,
                asio::buffer(bh_buf.data(), bh_buf.size()),
                asio::use_awaitable);
            co_await asio::async_write_at(
                fp, 0,
                asio::buffer(hdr_buf.data(), hdr_buf.size()),
                asio::use_awaitable);
        }
        catch (const std::exception&)
        {
            has_failed.store(true, std::memory_order_release);
        }
    }

    // Packs per-tile 64B-block summary bytes into the bucket-major summary table and
    // writes it directly after the bitmap payload (both offset and size are 512 KiB-aligned).
    asio::awaitable<void> build_task_summary(asio::random_access_file& fp,
                                             const std::vector<std::uint8_t>& tile_summaries,
                                             std::size_t total_tasks)
    {
        std::size_t summary_bytes = static_cast<std::size_t>(bitmap_plan.summary_bytes);
        aligned_buffer summary_buffer(summary_bytes);
        details::pack_tile_summaries(
            tile_summaries.data(),
            total_tasks,
            bitmap_plan.summary_words,
            reinterpret_cast<std::uint64_t*>(summary_buffer.write_data()));
        summary_buffer.commit(summary_bytes);

        std::uint64_t summary_offset = bitmap_plan.hdr.payload_offset + bitmap_plan.payload_bytes;
        try
        {
            std::size_t written = co_await asio::async_write_at(
                fp,
                summary_offset,
                asio::buffer(summary_buffer.data(), summary_buffer.size()),
                asio::use_awaitable);
            report_progress(written);
        }
        catch (const std::exception&)
        {
            has_failed.store(true, std::memory_order_release);
        }
    }

    // Writes the final 256 KiB counts[65536] table to HEXBITMAP_DIRECTORY_OFFSET (0x1000).
    // Both offset and size are exact 4 KiB multiples, satisfying direct-I/O alignment rules.
    asio::awaitable<void> build_task_counts_dir(asio::random_access_file& fp,
                                                const std::vector<std::uint32_t>& total_counts)
    {
        aligned_buffer counts_buffer(details::counts_bytes);
        counts_buffer.append(total_counts.data(), details::counts_bytes);

        try
        {
            co_await fp.async_write_some_at(HEXBITMAP_DIRECTORY_OFFSET,
                                            asio::buffer(counts_buffer.data(), counts_buffer.size()),
                                            asio::use_awaitable);
        }
        catch (const std::exception&)
        {
            has_failed.store(true, std::memory_order_release);
        }
    }

    asio::awaitable<void> build_run_range(context& ctx,
                                          std::size_t worker_idx,
                                          std::size_t task_begin,
                                          std::size_t task_end,
                                          simd_mode target_simd,
                                          asio::random_access_file& out_fp,
                                          std::vector<std::uint32_t>& ref_local_counts,
                                          std::uint8_t* tile_summaries_ptr)
    {
        aligned_buffer block_buffer(bitmap_compiler::block_bytes(details::tile_words));
        build_scratch scratch_buffer{};
        scratch_buffer.counts.assign(details::buckets, 0);

        for (std::size_t i = task_begin; i < task_end; ++i)
        {
            // Relaxed poll suffices for best-effort early bailout once a sibling fails.
            if (has_failed.load(std::memory_order_relaxed))
                break;

            std::size_t word_begin = i * details::tile_words;
            std::size_t word_count = std::min(details::tile_words, bitmap_plan.total_words - word_begin);
            scratch_buffer.tile_summary = tile_summaries_ptr
                ? (tile_summaries_ptr + i * details::buckets)
                : nullptr;
            block_buffer.clear();

            std::size_t written_bytes = co_await builder::build_tile(ctx,
                                                                     worker_idx,
                                                                     word_begin,
                                                                     word_count,
                                                                     block_buffer.write_data(),
                                                                     block_buffer.writable_size(),
                                                                     scratch_buffer,
                                                                     bitmap_plan.ctx.page_size,
                                                                     target_simd);
            if (written_bytes == 0) {
                has_failed.store(true, std::memory_order_release);
                break;
            }

            block_buffer.commit(written_bytes);
            std::uint64_t file_offset = bitmap_compiler::block_file_offset(word_begin);

            try
            {
                report_progress(co_await out_fp.async_write_some_at(
                    file_offset,
                    asio::buffer(block_buffer.data(), block_buffer.size()),
                    asio::use_awaitable));
            }
            catch (const std::exception&)
            {
                has_failed.store(true, std::memory_order_release);
                break;
            }
        }

        if (!has_failed.load(std::memory_order_acquire))
            ref_local_counts.swap(scratch_buffer.counts);
    }

    // Invoked at most once per tile (~32 MiB). Fast-paths with zero locking when no
    // callback is registered; otherwise serializes updates so callbacks observe strictly
    // monotonic byte counts and do not need external synchronization.
    void report_progress(std::size_t delta_bytes)
    {
        if (!on_progress)
            return;

        std::scoped_lock lock(progress_mutex);
        completed_bytes += delta_bytes;
        on_progress(completed_bytes, bitmap_plan.file_bytes);
    }
private:
    asio::io_context& io_context;
    std::filesystem::path hit_path;
    details::bitmap_plan  bitmap_plan;
    std::size_t           inflight_tasks;
    std::atomic<bool>     has_failed;
    progress_callback     on_progress;
    std::mutex            progress_mutex;
    std::uint64_t         completed_bytes;
};

namespace details
{
    static inline std::size_t resolve_run_threads(std::size_t threads) noexcept
    {
        std::size_t hardware_threads = std::thread::hardware_concurrency();
        std::size_t fallback_threads = hardware_threads ? hardware_threads : 1;
        return threads ? threads : fallback_threads;
    }

    static inline void build_dispatch(asio::io_context& io_context, std::size_t run_threads)
    {
        // Drive io_context across `run_threads - 1` background jthreads plus the calling
        // thread, then join all workers before returning.
        std::vector<std::jthread> worker_threads;

        for (std::size_t i = 0; i < run_threads; ++i)
        {
            worker_threads.emplace_back([&] () { io_context.run(); });
        }

        io_context.run();
        worker_threads.clear();
    }

    // All stateless helpers below follow the C-style convention: `false` on success, `true` on failure.
    template <typename Tag>
    static inline bool run_build_impl(asio::io_context& io_context,
                                      typename builder_traits<Tag>::context ctx,
                                      const std::filesystem::path& hit_path,
                                      std::size_t page_size,
                                      simd_mode mode,
                                      std::size_t run_threads,
                                      std::size_t queue_depth,
                                      bitmap_progress_callback progress)
    {
        if (!generic_builder<Tag>::valid(ctx) || ctx.size < 2)
            return true;

        bitmap_workflow<Tag> workflow(io_context);
        if (workflow.init(hit_path, ctx.size, page_size, run_threads, queue_depth))
            return true;

        workflow.start(std::move(ctx), mode, std::move(progress));

        build_dispatch(io_context, run_threads);

        return workflow.failed();
    }

    template <typename Tag>
    static inline asio::awaitable<bool> run_build_coro(asio::io_context& io_context,
                                                       typename builder_traits<Tag>::context ctx,
                                                       const std::filesystem::path& hit_path,
                                                       std::size_t page_size,
                                                       simd_mode mode,
                                                       std::size_t run_threads,
                                                       std::size_t queue_depth,
                                                       bitmap_progress_callback progress)
    {
        if (!generic_builder<Tag>::valid(ctx) || ctx.size < 2)
            co_return true;

        bitmap_workflow<Tag> workflow(io_context);
        if (workflow.init(hit_path, ctx.size, page_size, run_threads, queue_depth))
            co_return true;

        co_return co_await workflow.build_async(std::move(ctx), mode, std::move(progress));
    }

    static inline std::size_t estimate_inflight_tasks(std::size_t input_size,
                                                      std::size_t page_size,
                                                      std::size_t run_threads,
                                                      std::size_t queue_depth) noexcept
    {
        bitmap_plan plan{};
        if (!make_plan(input_size, page_size, plan))
            return 0;

        return builder_traits<file_builder_tag>::calc_inflight_tasks(plan, run_threads, queue_depth);
    }

    // Coroutine implementations for non-blocking stateless interfaces. Paths and callbacks
    // are taken by value so the coroutine frame owns them safely across suspension points.
    // Returns `false` on success, `true` on failure.
    static inline asio::awaitable<bool> async_build_to_file_coro(asio::io_context& io_context,
                                                                 void* data,
                                                                 std::size_t size,
                                                                 std::filesystem::path hit_path,
                                                                 std::size_t page_size,
                                                                 simd_mode mode,
                                                                 std::size_t threads,
                                                                 std::size_t queue_depth,
                                                                 bitmap_progress_callback progress)
    {
        if (!data || size < 2)
            co_return true;

        std::size_t run_threads = resolve_run_threads(threads);
        auto ctx = generic_builder<memory_builder_tag>::prepare(data, size);
        co_return co_await run_build_coro<memory_builder_tag>(
            io_context, std::move(ctx), hit_path, page_size, mode,
            run_threads, queue_depth, std::move(progress));
    }

    static inline asio::awaitable<bool> async_build_file_coro(asio::io_context& io_context,
                                                              std::filesystem::path target_path,
                                                              std::filesystem::path hit_path,
                                                              std::size_t page_size,
                                                              simd_mode mode,
                                                              std::size_t threads,
                                                              std::size_t queue_depth,
                                                              bitmap_progress_callback progress)
    {
        std::error_code ec;
        std::uint64_t file_size = std::filesystem::file_size(target_path, ec);

        if (ec || file_size < 2 || file_size > std::numeric_limits<std::size_t>::max())
            co_return true;

        std::size_t run_threads = resolve_run_threads(threads);
        std::size_t input_size = static_cast<std::size_t>(file_size);
        std::size_t inflight = estimate_inflight_tasks(input_size, page_size, run_threads, queue_depth);
        if (inflight == 0)
            co_return true;

        auto ctx = generic_builder<file_builder_tag>::prepare(
            io_context, std::move(target_path), input_size, inflight, page_size);
        co_return co_await run_build_coro<file_builder_tag>(
            io_context, std::move(ctx), hit_path, page_size, mode,
            run_threads, queue_depth, std::move(progress));
    }

    inline bool dispatch_build(builder_mode build_mode,
                               void* data,
                               std::size_t size,
                               const std::filesystem::path& target_path,
                               const std::filesystem::path& hit_path,
                               std::size_t page_size,
                               simd_mode mode,
                               std::size_t threads,
                               std::size_t queue_depth,
                               bitmap_progress_callback progress)
    {
        std::size_t run_threads = resolve_run_threads(threads);
        asio::io_context io_context;

        auto dispatch = [&]<typename T>(std::type_identity<T>,
                                        typename builder_traits<T>::context ctx) -> bool
        {
            return run_build_impl<T>(io_context, std::move(ctx), hit_path,
                                     page_size, mode, run_threads, queue_depth,
                                     std::move(progress));
        };

        switch (build_mode)
        {
            case builder_mode::memory:
            {
                if (!data || size < 2)
                    return true;
                auto ctx = generic_builder<memory_builder_tag>::prepare(data, size);
                return dispatch(std::type_identity<memory_builder_tag>{}, std::move(ctx));
            }
            case builder_mode::file:
            {
                std::error_code ec;
                std::uint64_t file_size = std::filesystem::file_size(target_path, ec);
                if (ec || file_size < 2 || file_size > std::numeric_limits<std::size_t>::max())
                    return true;

                std::size_t input_size = static_cast<std::size_t>(file_size);
                std::size_t inflight = estimate_inflight_tasks(input_size, page_size, run_threads, queue_depth);
                if (inflight == 0)
                    return true;

                auto ctx = generic_builder<file_builder_tag>::prepare(
                    io_context, target_path, input_size, inflight, page_size);
                return dispatch(std::type_identity<file_builder_tag>{}, std::move(ctx));
            }
            default: break;
        }

        return true;
    }
}

struct bitmap_compiler_async
{
    using progress_callback = bitmap_progress_callback;

    static bool build_to_file(void* data,
                              std::size_t size,
                              const std::filesystem::path& hit_path,
                              std::size_t page_size = 4096,
                              simd_mode mode = simd_mode::auto_select,
                              std::size_t threads = 0,
                              std::size_t queue_depth = 8,
                              progress_callback progress = {})
    {
        return details::dispatch_build(builder_mode::memory,
                                       data, size, std::filesystem::path{},
                                       hit_path, page_size, mode,
                                       threads, queue_depth, std::move(progress));
    }

    template <typename V>
        requires details::is_container_buffer_v<V>
    static bool build_to_file(const V& range,
                              const std::filesystem::path& hit_path,
                              std::size_t page_size = 4096,
                              simd_mode mode = simd_mode::auto_select,
                              std::size_t threads = 0,
                              std::size_t queue_depth = 8,
                              progress_callback progress = {})
    {
        auto bytes = details::to_byte_range(range);
        return build_to_file(bytes.data(), bytes.size(),
                             hit_path, page_size, mode,
                             threads, queue_depth, std::move(progress));
    }

    static bool build_file(const std::filesystem::path& target_path,
                           const std::filesystem::path& hit_path,
                           std::size_t page_size = 4096,
                           simd_mode mode = simd_mode::auto_select,
                           std::size_t threads = 0,
                           std::size_t queue_depth = 8,
                           progress_callback progress = {})
    {
        return details::dispatch_build(builder_mode::file,
                                       nullptr, 0, target_path,
                                       hit_path, page_size, mode,
                                       threads, queue_depth, std::move(progress));
    }

    // Non-blocking Asio entry points supporting both `co_await` (default token:
    // `asio::use_awaitable`) and any Asio CompletionToken (callback `(std::exception_ptr, bool)`,
    // `asio::use_future`, `asio::detached`, `asio::deferred`, etc.).
    // Caller must keep `data` alive until the asynchronous build completes.
    template <typename CompletionToken = asio::use_awaitable_t<>>
    static auto async_build_to_file(asio::io_context& io_context,
                                    void* data,
                                    std::size_t size,
                                    const std::filesystem::path& hit_path,
                                    std::size_t page_size = 4096,
                                    simd_mode mode = simd_mode::auto_select,
                                    std::size_t threads = 0,
                                    std::size_t queue_depth = 8,
                                    progress_callback progress = {},
                                    CompletionToken&& token = asio::use_awaitable_t<>{})
    {
        auto async_exec = asio::require(io_context.get_executor(), asio::execution::blocking.never);
        return asio::co_spawn(async_exec,
                              details::async_build_to_file_coro(io_context, data, size, hit_path,
                                                                page_size, mode,
                                                                threads, queue_depth, std::move(progress)),
                              std::forward<CompletionToken>(token));
    }

    template <typename V, typename CompletionToken = asio::use_awaitable_t<>>
        requires details::is_container_buffer_v<V>
    static auto async_build_to_file(asio::io_context& io_context,
                                    const V& range,
                                    const std::filesystem::path& hit_path,
                                    std::size_t page_size = 4096,
                                    simd_mode mode = simd_mode::auto_select,
                                    std::size_t threads = 0,
                                    std::size_t queue_depth = 8,
                                    progress_callback progress = {},
                                    CompletionToken&& token = asio::use_awaitable_t<>{})
    {
        auto bytes = details::to_byte_range(range);
        return async_build_to_file(io_context, bytes.data(), bytes.size(),
                                   hit_path, page_size, mode,
                                   threads, queue_depth, std::move(progress),
                                   std::forward<CompletionToken>(token));
    }

    template <typename CompletionToken = asio::use_awaitable_t<>>
    static auto async_build_file(asio::io_context& io_context,
                                 const std::filesystem::path& target_path,
                                 const std::filesystem::path& hit_path,
                                 std::size_t page_size = 4096,
                                 simd_mode mode = simd_mode::auto_select,
                                 std::size_t threads = 0,
                                 std::size_t queue_depth = 8,
                                 progress_callback progress = {},
                                 CompletionToken&& token = asio::use_awaitable_t<>{})
    {
        auto async_exec = asio::require(io_context.get_executor(), asio::execution::blocking.never);
        return asio::co_spawn(
            async_exec,
            details::async_build_file_coro(io_context, target_path, hit_path,
                                           page_size, mode,
                                           threads, queue_depth, std::move(progress)),
            std::forward<CompletionToken>(token));
    }
};

inline bool build_bitmap_async(void* data,
                               std::size_t size,
                               const std::filesystem::path& hit_path,
                               std::size_t page_size = 4096,
                               simd_mode mode = simd_mode::auto_select,
                               std::size_t threads = 0,
                               std::size_t queue_depth = 8,
                               bitmap_progress_callback progress = {})
{
    return bitmap_compiler_async::build_to_file(data, size, hit_path, page_size, mode,
                                                threads, queue_depth, std::move(progress));
}

template <typename V>
    requires details::is_container_buffer_v<V>
inline bool build_bitmap_async(const V& range,
                               const std::filesystem::path& hit_path,
                               std::size_t page_size = 4096,
                               simd_mode mode = simd_mode::auto_select,
                               std::size_t threads = 0,
                               std::size_t queue_depth = 8,
                               bitmap_progress_callback progress = {})
{
    return bitmap_compiler_async::build_to_file(range, hit_path, page_size, mode,
                                                threads, queue_depth, std::move(progress));
}

inline bool build_bitmap_async(const std::filesystem::path& target_path,
                               const std::filesystem::path& hit_path,
                               std::size_t page_size = 4096,
                               simd_mode mode = simd_mode::auto_select,
                               std::size_t threads = 0,
                               std::size_t queue_depth = 8,
                               bitmap_progress_callback progress = {})
{
    return bitmap_compiler_async::build_file(target_path, hit_path, page_size, mode,
                                             threads, queue_depth, std::move(progress));
}

template <typename CompletionToken = asio::use_awaitable_t<>>
inline auto build_bitmap_async(asio::io_context& io_context,
                               void* data,
                               std::size_t size,
                               const std::filesystem::path& hit_path,
                               std::size_t page_size = 4096,
                               simd_mode mode = simd_mode::auto_select,
                               std::size_t threads = 0,
                               std::size_t queue_depth = 8,
                               bitmap_progress_callback progress = {},
                               CompletionToken&& token = asio::use_awaitable_t<>{})
{
    return bitmap_compiler_async::async_build_to_file(io_context, data, size, hit_path,
                                                      page_size, mode,
                                                      threads, queue_depth, std::move(progress),
                                                      std::forward<CompletionToken>(token));
}

template <typename V, typename CompletionToken = asio::use_awaitable_t<>>
    requires details::is_container_buffer_v<V>
inline auto build_bitmap_async(asio::io_context& io_context,
                               const V& range,
                               const std::filesystem::path& hit_path,
                               std::size_t page_size = 4096,
                               simd_mode mode = simd_mode::auto_select,
                               std::size_t threads = 0,
                               std::size_t queue_depth = 8,
                               bitmap_progress_callback progress = {},
                               CompletionToken&& token = asio::use_awaitable_t<>{})
{
    return bitmap_compiler_async::async_build_to_file(io_context, range, hit_path,
                                                      page_size, mode,
                                                      threads, queue_depth, std::move(progress),
                                                      std::forward<CompletionToken>(token));
}

template <typename CompletionToken = asio::use_awaitable_t<>>
inline auto build_bitmap_async(asio::io_context& io_context,
                               const std::filesystem::path& target_path,
                               const std::filesystem::path& hit_path,
                               std::size_t page_size = 4096,
                               simd_mode mode = simd_mode::auto_select,
                               std::size_t threads = 0,
                               std::size_t queue_depth = 8,
                               bitmap_progress_callback progress = {},
                               CompletionToken&& token = asio::use_awaitable_t<>{})
{
    return bitmap_compiler_async::async_build_file(io_context, target_path, hit_path,
                                                   page_size, mode,
                                                   threads, queue_depth, std::move(progress),
                                                   std::forward<CompletionToken>(token));
}

#endif