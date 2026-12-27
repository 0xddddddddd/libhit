#ifndef Py_LIMITED_API
#   define Py_LIMITED_API 0x030B0000 // Py_buffer requires 3.11+ Limited API
#endif
// Windows Python doesn't ship python3xx_d.lib, so drop _DEBUG just for Python.h.
#if defined(_DEBUG)
#   undef _DEBUG
#   include <Python.h>
#   define _DEBUG
#else
#   include <Python.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <string_view>
#include <vector>

#include <hex_match.hpp>

namespace
{
    static match_mode effective_mode(match_mode mode) noexcept
    {
        return mode == match_mode::auto_select ? details::detect_best_mode() : mode;
    }

    static bool mode_valid(int m) noexcept
    {
        switch (static_cast<match_mode>(m)) {
            case match_mode::auto_select:
            case match_mode::scalar:
                return true;
#if HEXMATCH_HAS_SSE2
            case match_mode::sse2:
                return true;
#endif
#if HEXMATCH_HAS_SSE41
            case match_mode::sse41:
                return true;
#endif
#if HEXMATCH_HAS_AVX2
            case match_mode::avx2:
                return true;
#endif
#if HEXMATCH_HAS_AVX512
            case match_mode::avx512:
                return true;
#endif
#if HEXMATCH_HAS_NEON
            case match_mode::neon:
                return true;
#endif
            default:
                return false;
        }
    }

    static bool mode_supported(match_mode mode) noexcept
    {
        switch (effective_mode(mode)) {
            case match_mode::scalar: return true;
#if HEXMATCH_HAS_SSE2
            case match_mode::sse2:   return details::cpu_ok<details::sse2>();
#endif
#if HEXMATCH_HAS_SSE41
            case match_mode::sse41:  return details::cpu_ok<details::sse41>();
#endif
#if HEXMATCH_HAS_AVX2
            case match_mode::avx2:   return details::cpu_ok<details::avx2>();
#endif
#if HEXMATCH_HAS_AVX512
            case match_mode::avx512: return details::cpu_ok<details::avx512>();
#endif
#if HEXMATCH_HAS_NEON
            case match_mode::neon:   return details::cpu_ok<details::neon>();
#endif
            default:                 return false;
        }
    }

    static std::size_t mode_tail_pad(match_mode effective) noexcept
    {
        switch (effective) {
            case match_mode::scalar: return 0;
            case match_mode::sse2:
            case match_mode::sse41:  return 64;
            case match_mode::avx2:   return 128;
#if HEXMATCH_HAS_AVX512
            case match_mode::avx512: return 256;
#endif
#if HEXMATCH_HAS_NEON
            case match_mode::neon:   return 64;
#endif
            default:                 return 256;
        }
    }

    static bool validate_mode(int raw_mode, match_mode& out_mode)
    {
        if (!mode_valid(raw_mode)) {
            PyErr_SetString(PyExc_ValueError, "invalid match mode");
            return false;
        }
        out_mode = static_cast<match_mode>(raw_mode);
        if (!mode_supported(out_mode)) {
            PyErr_SetString(PyExc_RuntimeError, "CPU does not support the requested SIMD mode");
            return false;
        }
        return true;
    }

    struct pattern_object
    {
        PyObject_HEAD
            std::vector<std::uint16_t> words;
    };

    static PyObject* g_pattern_type = nullptr;

    static void pattern_dealloc(PyObject* self)
    {
        auto* obj = reinterpret_cast<pattern_object*>(self);
        obj->words.~vector();
        auto* tp = Py_TYPE(self);
        if (auto tp_free = reinterpret_cast<freefunc>(PyType_GetSlot(tp, Py_tp_free))) {
            tp_free(self);
        } else {
            PyObject_Free(self);
        }
    }

    static Py_ssize_t pattern_len(PyObject* self)
    {
        auto* obj = reinterpret_cast<pattern_object*>(self);
        return static_cast<Py_ssize_t>(obj->words.size());
    }

    static PyObject* pattern_repr(PyObject* self)
    {
        auto* obj = reinterpret_cast<pattern_object*>(self);
        return PyUnicode_FromFormat("<libhit.pattern length=%zu>", obj->words.size());
    }

    static PyType_Slot pattern_type_slots[] = {
        { Py_tp_dealloc, reinterpret_cast<void*>(pattern_dealloc) },
        { Py_tp_repr,    reinterpret_cast<void*>(pattern_repr) },
        { Py_sq_length,  reinterpret_cast<void*>(pattern_len) },
        { 0, nullptr }
    };

    static PyType_Spec pattern_type_spec = {
        "libhit.pattern",
        sizeof(pattern_object),
        0,
        Py_TPFLAGS_DEFAULT,
        pattern_type_slots
    };

    static bool extract_pattern(PyObject* obj, std::vector<std::uint16_t>& out_words)
    {
        if (g_pattern_type && PyObject_TypeCheck(obj, reinterpret_cast<PyTypeObject*>(g_pattern_type))) {
            out_words = reinterpret_cast<pattern_object*>(obj)->words;
            return true;
        }

        const char* str = nullptr;
        Py_ssize_t len = 0;
        if (PyUnicode_Check(obj)) {
            str = PyUnicode_AsUTF8AndSize(obj, &len);
            if (!str) return false;
        } else if (PyBytes_Check(obj)) {
            if (PyBytes_AsStringAndSize(obj, const_cast<char**>(&str), &len) < 0) {
                return false;
            }
        } else {
            PyErr_SetString(PyExc_TypeError, "pattern must be a str, bytes, or libhit.pattern");
            return false;
        }

        out_words.clear();

        if (len <= 0 || parser_pattern(std::string_view(str, static_cast<std::size_t>(len)), out_words)) {
            PyErr_SetString(PyExc_ValueError, "invalid or empty hex pattern");
            return false;
        }
        return true;
    }

    static bool has_anchor(const std::vector<std::uint16_t>& words) noexcept
    {
        // The scanner requires at least two exact-byte anchors (mask == 0xFF).
        return std::count_if(words.begin(), words.end(), details::is_anchor) >= 2;
    }

    // Python buffers have no tail padding: SIMD scans the safe prefix,
    // scalar covers the tail window (including matches crossing simd_end).
    template <typename F>
    static const std::uint8_t* search_pattern_safe(const std::uint8_t* begin,
                                                   std::size_t len,
                                                   const std::vector<std::uint16_t>& words,
                                                   std::size_t index,
                                                   match_mode mode,
                                                   F&& cb)
    {
        const std::uint8_t* end = begin + len;
        if (words.empty() || words.size() > len || !has_anchor(words)) {
            return end;
        }

        const match_mode effective = effective_mode(mode);
        const std::size_t pad = mode_tail_pad(effective);

        if (pad == 0 || len <= pad) {
            return search_pattern(begin, end, words, std::forward<F>(cb), index, match_mode::scalar);
        }

        const std::uint8_t* simd_end = end - pad;
        std::size_t total_matches = 0;

        auto forward_cb = [&] (const std::uint8_t* pos) -> bool {
            ++total_matches;
            return cb(pos, total_matches) || (index != 0 && total_matches == index);
        };

        if (words.size() <= static_cast<std::size_t>(simd_end - begin)) {
            const std::uint8_t* hit = search_pattern(begin, simd_end, words,
                                                     forward_cb, 0, effective);
            if (hit != simd_end) {
                return hit;
            }
        }

        const std::size_t simd_len = static_cast<std::size_t>(simd_end - begin);
        const std::size_t tail_start_off = simd_len > (words.size() - 1)
            ? simd_len - (words.size() - 1)
            : 0;
        const std::uint8_t* tail_begin = begin + tail_start_off;
        if (words.size() <= static_cast<std::size_t>(end - tail_begin)) {
            const std::uint8_t* hit = search_pattern(tail_begin, end, words,
                                                     forward_cb, 0, match_mode::scalar);
            if (hit != end) {
                return hit;
            }
        }

        return end;
    }

    template <typename F>
    static bool search_pattern_seh(const std::uint8_t* begin, std::size_t len,
                                   const std::vector<std::uint16_t>& words,
                                   std::size_t index, match_mode mode, F&& filter,
                                   const std::uint8_t*& hit, unsigned long& seh_code) noexcept
    {
#if defined(_MSC_VER)
        __try {
            hit = search_pattern_safe(begin, len, words, index, mode, std::forward<F>(filter));
            return true;
        }
        __except (seh_code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
#else
        (void)seh_code;
        hit = search_pattern_safe(begin, len, words, index, mode, std::forward<F>(filter));
        return true;
#endif
    }

    static PyObject* py_compile(PyObject* /*self*/, PyObject* arg)
    {
        std::vector<std::uint16_t> words;
        if (!extract_pattern(arg, words)) {
            return nullptr;
        }
        if (!has_anchor(words)) {
            PyErr_SetString(PyExc_ValueError, "pattern must contain at least two exact-byte anchors, e.g. 48 8B instead of ?? or 4?");
            return nullptr;
        }

        auto* tp = reinterpret_cast<PyTypeObject*>(g_pattern_type);
        auto tp_alloc = reinterpret_cast<allocfunc>(PyType_GetSlot(tp, Py_tp_alloc));
        PyObject* raw = tp_alloc(tp, 0);
        if (!raw) return nullptr;

        auto* obj = reinterpret_cast<pattern_object*>(raw);
        new (&obj->words) std::vector<std::uint16_t>(std::move(words));
        return raw;
    }

    static PyObject* py_best_mode(PyObject* /*self*/, PyObject* /*unused*/)
    {
        return PyLong_FromLong(static_cast<long>(details::detect_best_mode()));
    }

    static PyObject* py_cpu_ok(PyObject* /*self*/, PyObject* arg)
    {
        const long raw = PyLong_AsLong(arg);
        if (raw == -1 && PyErr_Occurred()) {
            return nullptr;
        }
        if (!mode_valid(static_cast<int>(raw))) {
            PyErr_SetString(PyExc_ValueError, "invalid match mode");
            return nullptr;
        }
        return PyBool_FromLong(mode_supported(static_cast<match_mode>(raw)) ? 1 : 0);
    }

    static bool call_py_filter(PyObject* filter, std::size_t off, std::size_t nth, bool& error)
    {
        if (error) return true;
        PyObject* py_off = PyLong_FromSize_t(off);
        PyObject* py_nth = PyLong_FromSize_t(nth);
        if (!py_off || !py_nth) {
            Py_XDECREF(py_off);
            Py_XDECREF(py_nth);
            error = true;
            return true;
        }
        PyObject* res = PyObject_CallFunctionObjArgs(filter, py_off, py_nth, nullptr);
        Py_DECREF(py_off);
        Py_DECREF(py_nth);
        if (!res) {
            error = true;
            return true;
        }
        const int truth = PyObject_IsTrue(res);
        Py_DECREF(res);
        if (truth < 0) {
            error = true;
            return true;
        }
        return truth != 0;
    }

    struct noop_filter
    {
        constexpr bool operator()(const std::uint8_t*, std::size_t) const noexcept { return false; }
    };

    struct collect_filter
    {
        const std::uint8_t* begin;
        std::vector<std::size_t>* offsets;

        bool operator()(const std::uint8_t* pos, std::size_t) const
        {
            offsets->push_back(static_cast<std::size_t>(pos - begin));
            return false;
        }
    };

    struct py_filter_ctx
    {
        const std::uint8_t* begin;
        PyObject* func;
        bool error = false;

        bool operator()(const std::uint8_t* pos, std::size_t nth) noexcept
        {
            return call_py_filter(func, static_cast<std::size_t>(pos - begin), nth, error);
        }
    };

    static bool scan_no_filter(const std::uint8_t* begin, std::size_t len,
                               const std::vector<std::uint16_t>& words,
                               std::size_t index, match_mode mode,
                               const std::uint8_t*& hit, unsigned long& seh_code)
    {
        bool ok = true;
        Py_BEGIN_ALLOW_THREADS
            ok = search_pattern_seh(begin, len, words, index, mode, noop_filter{}, hit, seh_code);
        Py_END_ALLOW_THREADS
            return ok;
    }

    static bool scan_with_filter(const std::uint8_t* begin, std::size_t len,
                                 const std::vector<std::uint16_t>& words,
                                 std::size_t index, match_mode mode, PyObject* filter,
                                 const std::uint8_t*& hit, unsigned long& seh_code, bool& cb_error)
    {
        py_filter_ctx ctx{ begin, filter, false };
        const bool ok = search_pattern_seh(begin, len, words, index, mode, ctx, hit, seh_code);
        cb_error = ctx.error;
        return ok;
    }

    static PyObject* finish_find(const std::uint8_t* begin, const std::uint8_t* hit, const std::uint8_t* end,
                                 bool ok, unsigned long seh_code, bool cb_error)
    {
        if (!ok) {
            PyErr_Clear();
            PyErr_Format(PyExc_RuntimeError, "access violation during scan (seh 0x%08lx)", seh_code);
            return nullptr;
        }
        if (cb_error) {
            return nullptr;
        }
        if (hit == end) {
            Py_RETURN_NONE;
        }
        return PyLong_FromSize_t(static_cast<std::size_t>(hit - begin));
    }

    static PyObject* py_find(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pattern", "index", "mode", "filter", nullptr };
        Py_buffer view{};
        PyObject* pat_obj = nullptr;
        Py_ssize_t index = 1;
        int raw_mode = static_cast<int>(match_mode::auto_select);
        PyObject* filter_obj = Py_None;

        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*O|niO", const_cast<char**>(kwlist),
                                         &view, &pat_obj, &index, &raw_mode, &filter_obj)) {
            return nullptr;
        }

        match_mode mode = match_mode::auto_select;
        std::vector<std::uint16_t> words;
        const bool use_filter = (filter_obj != Py_None);
        if (index < 0 || !validate_mode(raw_mode, mode) || !extract_pattern(pat_obj, words) ||
            (use_filter && !PyCallable_Check(filter_obj))) {
            if (index < 0) PyErr_SetString(PyExc_ValueError, "index must be >= 0");
            else if (use_filter && !PyCallable_Check(filter_obj) && !PyErr_Occurred())
                PyErr_SetString(PyExc_TypeError, "filter must be callable or None");
            PyBuffer_Release(&view);
            return nullptr;
        }

        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const std::size_t len = static_cast<std::size_t>(view.len);
        const auto* end = begin + len;
        const std::uint8_t* hit = end;
        unsigned long seh_code = 0;
        bool cb_error = false;

        const bool ok = use_filter
            ? scan_with_filter(begin, len, words, static_cast<std::size_t>(index), mode, filter_obj, hit, seh_code, cb_error)
            : scan_no_filter(begin, len, words, static_cast<std::size_t>(index), mode, hit, seh_code);

        PyBuffer_Release(&view);
        return finish_find(begin, hit, end, ok, seh_code, cb_error);
    }

    static PyObject* py_find_all(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pattern", "mode", nullptr };
        Py_buffer view{};
        PyObject* pat_obj = nullptr;
        int raw_mode = static_cast<int>(match_mode::auto_select);

        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*O|i", const_cast<char**>(kwlist),
                                         &view, &pat_obj, &raw_mode)) {
            return nullptr;
        }

        match_mode mode = match_mode::auto_select;
        std::vector<std::uint16_t> words;
        if (!validate_mode(raw_mode, mode) || !extract_pattern(pat_obj, words)) {
            PyBuffer_Release(&view);
            return nullptr;
        }

        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const std::size_t len = static_cast<std::size_t>(view.len);
        std::vector<std::size_t> offsets;

        const std::uint8_t* unused_hit = nullptr;
        collect_filter collector{ begin, &offsets };
        unsigned long seh_code = 0;
        bool ok = true;

        Py_BEGIN_ALLOW_THREADS
            ok = search_pattern_seh(begin, len, words, 0, mode, collector, unused_hit, seh_code);
        Py_END_ALLOW_THREADS

            PyBuffer_Release(&view);
        if (!ok) {
            PyErr_Format(PyExc_RuntimeError, "access violation during scan (seh 0x%08lx)", seh_code);
            return nullptr;
        }

        PyObject* list = PyList_New(static_cast<Py_ssize_t>(offsets.size()));
        if (!list) return nullptr;
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            PyObject* item = PyLong_FromSize_t(offsets[i]);
            if (!item) {
                Py_DECREF(list);
                return nullptr;
            }
            PyList_SetItem(list, static_cast<Py_ssize_t>(i), item); // steals ref
        }
        return list;
    }

    static bool check_bounds(std::size_t len, Py_ssize_t pos, Py_ssize_t offset,
                             std::size_t width, std::size_t& out_idx)
    {
        const auto target = static_cast<std::int64_t>(pos) + static_cast<std::int64_t>(offset);
        if (target < 0 || static_cast<std::uint64_t>(target) + width > len) {
            PyErr_SetString(PyExc_IndexError, "read offset out of buffer bounds");
            return false;
        }
        out_idx = static_cast<std::size_t>(target);
        return true;
    }

    static bool read_disp(const std::uint8_t* base, std::size_t disp_size, bool is_signed, std::int64_t& out)
    {
        switch (disp_size) {
            case 1:
                if (is_signed) { std::int8_t v{}; std::memcpy(&v, base, 1); out = v; } else { std::uint8_t v{}; std::memcpy(&v, base, 1); out = v; }
                return true;
            case 2:
                if (is_signed) { std::int16_t v{}; std::memcpy(&v, base, 2); out = v; } else { std::uint16_t v{}; std::memcpy(&v, base, 2); out = v; }
                return true;
            case 4:
                if (is_signed) { std::int32_t v{}; std::memcpy(&v, base, 4); out = v; } else { std::uint32_t v{}; std::memcpy(&v, base, 4); out = v; }
                return true;
            case 8:
                if (is_signed) { std::int64_t v{}; std::memcpy(&v, base, 8); out = v; } else { std::uint64_t v{}; std::memcpy(&v, base, 8); out = static_cast<std::int64_t>(v); }
                return true;
            default:
                PyErr_SetString(PyExc_ValueError, "disp_size must be 1, 2, 4, or 8");
                return false;
        }
    }

    static PyObject* read_value(const std::uint8_t* ptr, std::size_t remain, std::string_view fmt)
    {
        auto need = [&] (std::size_t n) -> bool {
            if (n > remain) {
                PyErr_SetString(PyExc_IndexError, "value read out of buffer bounds");
                return false;
            }
            return true;
        };

        if (fmt == "u8" || fmt == "B") { if (!need(1)) return nullptr; std::uint8_t v{};  std::memcpy(&v, ptr, 1); return PyLong_FromUnsignedLong(v); }
        if (fmt == "i8" || fmt == "b") { if (!need(1)) return nullptr; std::int8_t v{};   std::memcpy(&v, ptr, 1); return PyLong_FromLong(v); }
        if (fmt == "u16" || fmt == "H") { if (!need(2)) return nullptr; std::uint16_t v{}; std::memcpy(&v, ptr, 2); return PyLong_FromUnsignedLong(v); }
        if (fmt == "i16" || fmt == "h") { if (!need(2)) return nullptr; std::int16_t v{};  std::memcpy(&v, ptr, 2); return PyLong_FromLong(v); }
        if (fmt == "u32" || fmt == "I") { if (!need(4)) return nullptr; std::uint32_t v{}; std::memcpy(&v, ptr, 4); return PyLong_FromUnsignedLong(v); }
        if (fmt == "i32" || fmt == "i") { if (!need(4)) return nullptr; std::int32_t v{};  std::memcpy(&v, ptr, 4); return PyLong_FromLong(v); }
        if (fmt == "u64" || fmt == "Q") { if (!need(8)) return nullptr; std::uint64_t v{}; std::memcpy(&v, ptr, 8); return PyLong_FromUnsignedLongLong(v); }
        if (fmt == "i64" || fmt == "q") { if (!need(8)) return nullptr; std::int64_t v{};  std::memcpy(&v, ptr, 8); return PyLong_FromLongLong(v); }
        if (fmt == "f32" || fmt == "f") { if (!need(4)) return nullptr; float v{};         std::memcpy(&v, ptr, 4); return PyFloat_FromDouble(static_cast<double>(v)); }
        if (fmt == "f64" || fmt == "d") { if (!need(8)) return nullptr; double v{};        std::memcpy(&v, ptr, 8); return PyFloat_FromDouble(v); }

        PyErr_SetString(PyExc_ValueError, "fmt must be one of u8/i8/u16/i16/u32/i32/u64/i64/f32/f64 (or B/b/H/h/I/i/Q/q/f/d)");
        return nullptr;
    }

    static PyObject* py_resolve_address(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pos", "offset", nullptr };
        Py_buffer view{};
        Py_ssize_t pos = 0;
        Py_ssize_t offset = 0;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*n|n", const_cast<char**>(kwlist),
                                         &view, &pos, &offset)) {
            return nullptr;
        }
        const auto len = static_cast<std::size_t>(view.len);
        PyBuffer_Release(&view);
        std::size_t idx = 0;
        if (!check_bounds(len, pos, offset, 0, idx)) return nullptr;
        return PyLong_FromSize_t(idx);
    }

    static PyObject* py_resolve_relative(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pos", "offset", "disp_offset", "instr_size", "disp_size", "signed", nullptr };
        Py_buffer view{};
        Py_ssize_t pos = 0;
        Py_ssize_t offset = 0;
        Py_ssize_t disp_offset = 1;
        Py_ssize_t instr_size = 5;
        Py_ssize_t disp_size = 4;
        int is_signed = 1;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*n|nnnnp", const_cast<char**>(kwlist),
                                         &view, &pos, &offset, &disp_offset, &instr_size, &disp_size, &is_signed)) {
            return nullptr;
        }

        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto len = static_cast<std::size_t>(view.len);
        std::size_t disp_idx = 0;
        if (disp_size <= 0 || disp_offset < 0 ||
            !check_bounds(len, pos, offset + disp_offset, static_cast<std::size_t>(disp_size), disp_idx)) {
            PyBuffer_Release(&view);
            if (!PyErr_Occurred()) {
                PyErr_SetString(PyExc_ValueError, "disp_offset must be >= 0 and disp_size must be > 0");
            }
            return nullptr;
        }

        std::int64_t disp = 0;
        const bool ok = read_disp(begin + disp_idx, static_cast<std::size_t>(disp_size), is_signed != 0, disp);
        PyBuffer_Release(&view);
        if (!ok) return nullptr;

        const std::int64_t target = static_cast<std::int64_t>(pos) + static_cast<std::int64_t>(offset)
            + static_cast<std::int64_t>(instr_size) + disp;
        return PyLong_FromLongLong(target);
    }

    static PyObject* py_resolve_value(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pos", "fmt", "offset", nullptr };
        Py_buffer view{};
        Py_ssize_t pos = 0;
        const char* fmt = "u32";
        Py_ssize_t fmt_len = 3;
        Py_ssize_t offset = 0;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*ns#|n", const_cast<char**>(kwlist),
                                         &view, &pos, &fmt, &fmt_len, &offset)) {
            return nullptr;
        }
        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto len = static_cast<std::size_t>(view.len);
        std::size_t idx = 0;
        if (!check_bounds(len, pos, offset, 0, idx)) {
            PyBuffer_Release(&view);
            return nullptr;
        }
        PyObject* ret = read_value(begin + idx, len - idx, std::string_view(fmt, static_cast<std::size_t>(fmt_len)));
        PyBuffer_Release(&view);
        return ret;
    }

    static PyObject* py_resolve_bytes(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pos", "length", "offset", nullptr };
        Py_buffer view{};
        Py_ssize_t pos = 0;
        Py_ssize_t length = 0;
        Py_ssize_t offset = 0;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*nn|n", const_cast<char**>(kwlist),
                                         &view, &pos, &length, &offset)) {
            return nullptr;
        }
        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto len = static_cast<std::size_t>(view.len);
        if (length < 0) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_ValueError, "length must be >= 0");
            return nullptr;
        }
        std::size_t idx = 0;
        if (!check_bounds(len, pos, offset, static_cast<std::size_t>(length), idx)) {
            PyBuffer_Release(&view);
            return nullptr;
        }
        PyObject* ret = PyBytes_FromStringAndSize(reinterpret_cast<const char*>(begin + idx), length);
        PyBuffer_Release(&view);
        return ret;
    }

    static PyObject* py_resolve_string(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pos", "offset", "max_len", nullptr };
        Py_buffer view{};
        Py_ssize_t pos = 0;
        Py_ssize_t offset = 0;
        Py_ssize_t max_len = 0;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*n|nn", const_cast<char**>(kwlist),
                                         &view, &pos, &offset, &max_len)) {
            return nullptr;
        }
        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto len = static_cast<std::size_t>(view.len);
        if (max_len < 0) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_ValueError, "max_len must be >= 0");
            return nullptr;
        }
        std::size_t idx = 0;
        if (!check_bounds(len, pos, offset, 0, idx)) {
            PyBuffer_Release(&view);
            return nullptr;
        }
        const std::size_t avail = len - idx;
        const std::size_t limit = (max_len > 0) ? std::min<std::size_t>(static_cast<std::size_t>(max_len), avail) : avail;
        const auto* s = reinterpret_cast<const char*>(begin + idx);
        const auto* nul = static_cast<const char*>(std::memchr(s, '\0', limit));
        const std::size_t slen = nul ? static_cast<std::size_t>(nul - s) : limit;
        PyObject* ret = PyBytes_FromStringAndSize(s, static_cast<Py_ssize_t>(slen));
        PyBuffer_Release(&view);
        return ret;
    }

    static PyObject* py_resolve_relative_value(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pos", "fmt", "offset", "disp_offset", "instr_size", "disp_size", "signed", nullptr };
        Py_buffer view{};
        Py_ssize_t pos = 0;
        const char* fmt = "u32";
        Py_ssize_t fmt_len = 3;
        Py_ssize_t offset = 0;
        Py_ssize_t disp_offset = 1;
        Py_ssize_t instr_size = 5;
        Py_ssize_t disp_size = 4;
        int is_signed = 1;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*ns#|nnnnp", const_cast<char**>(kwlist),
                                         &view, &pos, &fmt, &fmt_len, &offset, &disp_offset, &instr_size, &disp_size, &is_signed)) {
            return nullptr;
        }
        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto len = static_cast<std::size_t>(view.len);
        std::size_t disp_idx = 0;
        if (disp_size <= 0 || disp_offset < 0 ||
            !check_bounds(len, pos, offset + disp_offset, static_cast<std::size_t>(disp_size), disp_idx)) {
            PyBuffer_Release(&view);
            if (!PyErr_Occurred()) {
                PyErr_SetString(PyExc_ValueError, "disp_offset must be >= 0 and disp_size must be > 0");
            }
            return nullptr;
        }
        std::int64_t disp = 0;
        if (!read_disp(begin + disp_idx, static_cast<std::size_t>(disp_size), is_signed != 0, disp)) {
            PyBuffer_Release(&view);
            return nullptr;
        }
        const std::int64_t target = static_cast<std::int64_t>(pos) + static_cast<std::int64_t>(offset)
            + static_cast<std::int64_t>(instr_size) + disp;
        if (target < 0 || static_cast<std::uint64_t>(target) >= len) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_IndexError, "relative target out of buffer bounds");
            return nullptr;
        }
        const auto tidx = static_cast<std::size_t>(target);
        PyObject* ret = read_value(begin + tidx, len - tidx, std::string_view(fmt, static_cast<std::size_t>(fmt_len)));
        PyBuffer_Release(&view);
        return ret;
    }

    static PyMethodDef libhit_methods[] = {
        { "compile",  py_compile, METH_O,
          "compile(pattern) -> pattern\npre-parse a hex signature string for repeated scans." },
        { "best_mode", py_best_mode, METH_NOARGS,
          "best_mode() -> int\nreturn the best supported simd mode for the current cpu." },
        { "cpu_ok", py_cpu_ok, METH_O,
          "cpu_ok(mode) -> bool\ncheck whether the current cpu supports the given mode." },
        { "find", reinterpret_cast<PyCFunction>(py_find), METH_VARARGS | METH_KEYWORDS,
          "find(data, pattern, index=1, mode=auto, filter=None) -> int | None\n"
          "find hex pattern offset in a contiguous bytes-like object (simd tail-safe)." },
        { "find_all", reinterpret_cast<PyCFunction>(py_find_all), METH_VARARGS | METH_KEYWORDS,
          "find_all(data, pattern, mode=auto) -> list[int]\n"
          "find all match offsets of a hex pattern in a contiguous bytes-like object." },
        { "resolve_address", reinterpret_cast<PyCFunction>(py_resolve_address), METH_VARARGS | METH_KEYWORDS,
          "resolve_address(data, pos, offset=0) -> int\nresolve match offset with bounds checking." },
        { "resolve_relative", reinterpret_cast<PyCFunction>(py_resolve_relative), METH_VARARGS | METH_KEYWORDS,
          "resolve_relative(data, pos, offset=0, disp_offset=1, instr_size=5, disp_size=4, signed=True) -> int\n"
          "resolve a relative jump/call target offset." },
        { "resolve_value", reinterpret_cast<PyCFunction>(py_resolve_value), METH_VARARGS | METH_KEYWORDS,
          "resolve_value(data, pos, fmt='u32', offset=0) -> int | float\n"
          "read a typed scalar value at pos + offset." },
        { "resolve_bytes", reinterpret_cast<PyCFunction>(py_resolve_bytes), METH_VARARGS | METH_KEYWORDS,
          "resolve_bytes(data, pos, length, offset=0) -> bytes\nread fixed-length bytes at pos + offset." },
        { "resolve_string", reinterpret_cast<PyCFunction>(py_resolve_string), METH_VARARGS | METH_KEYWORDS,
          "resolve_string(data, pos, offset=0, max_len=0) -> bytes\nread null-terminated or bounded bytes string." },
        { "resolve_relative_value", reinterpret_cast<PyCFunction>(py_resolve_relative_value), METH_VARARGS | METH_KEYWORDS,
          "resolve_relative_value(data, pos, fmt='u32', offset=0, disp_offset=1, instr_size=5, disp_size=4, signed=True) -> int | float\n"
          "resolve a relative target and read a typed scalar value there." },
        { nullptr, nullptr, 0, nullptr }
    };

    static PyModuleDef libhit_module = {
        PyModuleDef_HEAD_INIT,
        "libhit",
        "fast hex pattern matcher (simd tail-safe, bounds-checked resolvers, gil released on scans).\n"
        "github: https://github.com/0xddddddddd/libhit\n"
        "platforms: windows (x86/x64/arm64), linux (x86_64/aarch64/armv7l); other platforms coming later.\n\n"
        "notes:\n"
        "  - zero-copy reads via buffer protocol; caller must ensure the scan region\n"
        "    is valid, readable, and not freed/resized during the call.\n"
        "  - simd only scans the safe prefix, scalar handles the tail window.\n"
        "  - on windows msvc, seh faults during scan raise RuntimeError.\n"
        "  - unsupported isa raises RuntimeError instead of illegal instruction.\n"
        "  - resolve_* checks bounds against len(data) and raises IndexError.\n"
        "  - invalid patterns or patterns with fewer than two exact anchors raise ValueError.",
        -1,
        libhit_methods
    };
} // namespace

PyMODINIT_FUNC PyInit_libhit(void)
{
    PyObject* m = PyModule_Create(&libhit_module);
    if (!m) return nullptr;

    g_pattern_type = PyType_FromSpec(&pattern_type_spec);
    if (!g_pattern_type) {
        Py_DECREF(m);
        return nullptr;
    }
    if (PyModule_AddObjectRef(m, "pattern", g_pattern_type) < 0) {
        Py_DECREF(g_pattern_type);
        Py_DECREF(m);
        return nullptr;
    }

    PyModule_AddIntConstant(m, "auto", static_cast<long>(match_mode::auto_select));
    PyModule_AddIntConstant(m, "scalar", static_cast<long>(match_mode::scalar));
#if HEXMATCH_HAS_SSE2
    PyModule_AddIntConstant(m, "sse2", static_cast<long>(match_mode::sse2));
#endif
#if HEXMATCH_HAS_SSE41
    PyModule_AddIntConstant(m, "sse41", static_cast<long>(match_mode::sse41));
#endif
#if HEXMATCH_HAS_AVX2
    PyModule_AddIntConstant(m, "avx2", static_cast<long>(match_mode::avx2));
#endif
#if HEXMATCH_HAS_AVX512
    PyModule_AddIntConstant(m, "avx512", static_cast<long>(match_mode::avx512));
#endif
#if HEXMATCH_HAS_NEON
    PyModule_AddIntConstant(m, "neon", static_cast<long>(match_mode::neon));
#endif
    return m;
}
