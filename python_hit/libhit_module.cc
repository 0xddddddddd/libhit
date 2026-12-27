#define PY_SSIZE_T_CLEAN

#ifndef Py_LIMITED_API
#   define Py_LIMITED_API 0x030B0000
#endif

#if defined(_DEBUG)
#   undef _DEBUG
#   include <Python.h>
#   define _DEBUG
#else
#   include <Python.h>
#endif

#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#include <hex_match.hpp>

namespace
{
    struct gil_release
    {
        PyThreadState* state;
        explicit gil_release() noexcept : state(PyEval_SaveThread()) {}
        ~gil_release() noexcept { PyEval_RestoreThread(state); }
        gil_release(const gil_release&) = delete;
        gil_release& operator=(const gil_release&) = delete;
    };

    struct gil_acquire
    {
        PyGILState_STATE state;
        explicit gil_acquire() noexcept : state(PyGILState_Ensure()) {}
        ~gil_acquire() noexcept { PyGILState_Release(state); }
        gil_acquire(const gil_acquire&) = delete;
        gil_acquire& operator=(const gil_acquire&) = delete;
    };

    struct py_filter
    {
        const std::uint8_t* begin = nullptr;
        PyObject* func = Py_None;
        bool* error = nullptr;

        bool operator()(const std::uint8_t* pos, std::size_t nth) const noexcept
        {
            if (func == Py_None || *error) {
                return *error;
            }
            gil_acquire guard;
            PyObject* off_py = PyLong_FromSize_t(static_cast<std::size_t>(pos - begin));
            PyObject* nth_py = PyLong_FromSize_t(nth);
            PyObject* res = (off_py && nth_py)
                ? PyObject_CallFunctionObjArgs(func, off_py, nth_py, nullptr)
                : nullptr;
            Py_XDECREF(off_py);
            Py_XDECREF(nth_py);
            if (!res) {
                *error = true;
                return true;
            }
            const int stop = PyObject_IsTrue(res);
            Py_DECREF(res);
            if (stop < 0) {
                *error = true;
                return true;
            }
            return stop != 0;
        }
    };

    static bool validate_mode(int raw_mode, match_mode& out)
    {
        const auto mode = static_cast<match_mode>(raw_mode);
        const auto effective = (mode == match_mode::auto_select)
            ? details::detect_best_mode()
            : mode;

        bool ok = false;
        switch (effective) {
            case match_mode::scalar: ok = true; break;
#if HEXMATCH_HAS_SSE2
            case match_mode::sse2:   ok = details::cpu_ok<details::sse2>(); break;
#endif
#if HEXMATCH_HAS_SSE41
            case match_mode::sse41:  ok = details::cpu_ok<details::sse41>(); break;
#endif
#if HEXMATCH_HAS_AVX2
            case match_mode::avx2:   ok = details::cpu_ok<details::avx2>(); break;
#endif
#if HEXMATCH_HAS_AVX512
            case match_mode::avx512: ok = details::cpu_ok<details::avx512>(); break;
#endif
#if HEXMATCH_HAS_NEON
            case match_mode::neon:   ok = details::cpu_ok<details::neon>(); break;
#endif
            default:
                PyErr_SetString(PyExc_ValueError, "invalid match mode");
                return false;
        }

        if (!ok) {
            PyErr_SetString(PyExc_RuntimeError, "CPU does not support the requested SIMD mode");
            return false;
        }

        out = mode;
        return true;
    }

    static PyObject* py_search_pattern(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pattern", "index", "mode", "filter", nullptr };
        Py_buffer view{};
        const char* pat = nullptr;
        Py_ssize_t pat_len = 0;
        PyObject* index_obj = Py_None;
        int raw_mode = static_cast<int>(match_mode::auto_select);
        PyObject* filter_obj = Py_None;

        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*s#|OiO", const_cast<char**>(kwlist),
                                         &view, &pat, &pat_len, &index_obj, &raw_mode, &filter_obj)) {
            return nullptr;
        }

        if (filter_obj != Py_None && !PyCallable_Check(filter_obj)) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_TypeError, "filter must be callable or None");
            return nullptr;
        }

        match_mode mode = match_mode::auto_select;
        if (!validate_mode(raw_mode, mode)) {
            PyBuffer_Release(&view);
            return nullptr;
        }

        std::size_t index = (filter_obj != Py_None) ? 0 : 1;
        if (index_obj != Py_None) {
            const Py_ssize_t v = PyLong_AsSsize_t(index_obj);
            if (v < 0) {
                if (!PyErr_Occurred()) {
                    PyErr_SetString(PyExc_ValueError, "index must be >= 0");
                }
                PyBuffer_Release(&view);
                return nullptr;
            }
            index = static_cast<std::size_t>(v);
        }

        const auto data = std::span(static_cast<const std::uint8_t*>(view.buf),
                                    static_cast<std::size_t>(view.len));
        const auto kw = std::string_view(pat, static_cast<std::size_t>(pat_len));
        bool cb_error = false;

        const std::uint8_t* hit = nullptr;
        {
            gil_release guard;
            hit = search_pattern(data, kw, index, mode,
                                 py_filter{ data.data(), filter_obj, &cb_error });
        }

        PyBuffer_Release(&view);

        if (cb_error) {
            return nullptr;
        }
        if (hit == data.data() + data.size()) {
            Py_RETURN_NONE;
        }
        return PyLong_FromSize_t(static_cast<std::size_t>(hit - data.data()));
    }

    static PyObject* py_search_pattern_range(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = {
            "start", "end", "pattern", "index", "offset", "size", "type", "filter", "mode", nullptr
        };
        PyObject* start_obj = nullptr;
        PyObject* end_obj = nullptr;
        const char* pat = nullptr;
        Py_ssize_t pat_len = 0;
        PyObject* index_obj = Py_None;
        Py_ssize_t offset_raw = 0;
        Py_ssize_t size_raw = 0;
        int raw_type = static_cast<int>(match_address);
        PyObject* filter_obj = Py_None;
        int raw_mode = static_cast<int>(match_mode::auto_select);

        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "OOs#|OnniOi", const_cast<char**>(kwlist),
                                         &start_obj, &end_obj, &pat, &pat_len, &index_obj,
                                         &offset_raw, &size_raw, &raw_type, &filter_obj, &raw_mode)) {
            return nullptr;
        }

        const unsigned long long start_ull = PyLong_AsUnsignedLongLong(start_obj);
        if (start_ull == static_cast<unsigned long long>(-1) && PyErr_Occurred()) {
            return nullptr;
        }

        const unsigned long long end_ull = PyLong_AsUnsignedLongLong(end_obj);
        if (end_ull == static_cast<unsigned long long>(-1) && PyErr_Occurred()) {
            return nullptr;
        }

        if (start_ull > std::numeric_limits<std::uintptr_t>::max() ||
            end_ull > std::numeric_limits<std::uintptr_t>::max()) {
            PyErr_SetString(PyExc_OverflowError, "address exceeds platform pointer size");
            return nullptr;
        }

        if (offset_raw < 0 || size_raw < 0) {
            PyErr_SetString(PyExc_ValueError, "offset and size must be >= 0");
            return nullptr;
        }

        const auto type = static_cast<match_type>(raw_type);
        std::size_t read_size = 0;
        switch (type) {
            case match_constant:
                if (size_raw != 1 && size_raw != 2 && size_raw != 4 && size_raw != 8) {
                    PyErr_SetString(PyExc_ValueError, "size must be 1, 2, 4, or 8 for match_constant");
                    return nullptr;
                }
                read_size = static_cast<std::size_t>(size_raw);
                break;
            case match_imm:
                read_size = 5;
                break;
            case match_address:
                read_size = 0;
                break;
            default:
                PyErr_SetString(PyExc_ValueError, "invalid match_type");
                return nullptr;
        }

        if (filter_obj != Py_None && !PyCallable_Check(filter_obj)) {
            PyErr_SetString(PyExc_TypeError, "filter must be callable or None");
            return nullptr;
        }

        match_mode mode = match_mode::auto_select;
        if (!validate_mode(raw_mode, mode)) {
            return nullptr;
        }

        std::size_t index = (filter_obj != Py_None) ? 0 : 1;
        if (index_obj != Py_None) {
            const Py_ssize_t v = PyLong_AsSsize_t(index_obj);
            if (v < 0) {
                if (!PyErr_Occurred()) {
                    PyErr_SetString(PyExc_ValueError, "index must be >= 0");
                }
                return nullptr;
            }
            index = static_cast<std::size_t>(v);
        }

        const auto start_addr = static_cast<std::uintptr_t>(start_ull);
        const auto end_addr = static_cast<std::uintptr_t>(end_ull);
        if (start_addr >= end_addr) {
            return Py_BuildValue("(OO)", Py_False, Py_None);
        }

        const auto kw = std::string_view(pat, static_cast<std::size_t>(pat_len));
        const auto offset = static_cast<std::size_t>(offset_raw);
        const auto size = static_cast<std::size_t>(size_raw);
        const auto range_len = static_cast<std::size_t>(end_addr - start_addr);

        std::vector<std::uint16_t> words;
        if (parser_pattern(kw, words) || words.empty()) {
            return Py_BuildValue("(OO)", Py_False, Py_None);
        }

        if (offset > range_len || read_size > range_len - offset) {
            return Py_BuildValue("(OO)", Py_False, Py_None);
        }

        const std::size_t need = offset + read_size;
        const std::size_t extra = (need > words.size()) ? (need - words.size()) : 0;
        const auto safe_end = static_cast<std::uintptr_t>(end_addr - extra);

        std::uint64_t address = 0;
        bool cb_error = false;
        bool found = true;
        {
            gil_release guard;
            found = search_pattern(start_addr,
                                   safe_end,
                                   words,
                                   index,
                                   offset,
                                   size,
                                   type,
                                   address,
                                   py_filter{ reinterpret_cast<const std::uint8_t*>(start_addr),
                                              filter_obj, &cb_error },
                                   mode);
        }

        if (cb_error) {
            return nullptr;
        }

        if (found) {
            return Py_BuildValue("(OO)", Py_False, Py_None);
        }

        PyObject* py_val = PyLong_FromUnsignedLongLong(address);
        if (!py_val) {
            return nullptr;
        }

        PyObject* ret = Py_BuildValue("(OO)", Py_True, py_val);
        Py_DECREF(py_val);
        return ret;
    }

    template <typename Value>
    static PyObject* to_py_value(Value v)
    {
        if constexpr (std::is_floating_point_v<Value>) {
            return PyFloat_FromDouble(static_cast<double>(v));
        } else if constexpr (std::is_signed_v<Value>) {
            return PyLong_FromLongLong(static_cast<long long>(v));
        } else {
            return PyLong_FromUnsignedLongLong(static_cast<unsigned long long>(v));
        }
    }

    template <typename F>
    static PyObject* with_value_type(std::string_view fmt, F&& func)
    {
        if (fmt == "u8" || fmt == "B")  return func(std::type_identity<std::uint8_t>{});
        if (fmt == "i8" || fmt == "b")  return func(std::type_identity<std::int8_t>{});
        if (fmt == "u16" || fmt == "H") return func(std::type_identity<std::uint16_t>{});
        if (fmt == "i16" || fmt == "h") return func(std::type_identity<std::int16_t>{});
        if (fmt == "u32" || fmt == "I") return func(std::type_identity<std::uint32_t>{});
        if (fmt == "i32" || fmt == "i") return func(std::type_identity<std::int32_t>{});
        if (fmt == "u64" || fmt == "Q") return func(std::type_identity<std::uint64_t>{});
        if (fmt == "i64" || fmt == "q") return func(std::type_identity<std::int64_t>{});
        if (fmt == "f32" || fmt == "f") return func(std::type_identity<float>{});
        if (fmt == "f64" || fmt == "d") return func(std::type_identity<double>{});

        PyErr_SetString(PyExc_ValueError, "fmt must be one of u8/i8/u16/i16/u32/i32/u64/i64/f32/f64 (or B/b/H/h/I/i/Q/q/f/d)");
        return nullptr;
    }

    template <typename F>
    static PyObject* with_disp_type(Py_ssize_t disp_size, bool is_signed, F&& func)
    {
        switch (disp_size) {
            case 1: return is_signed ? func(std::type_identity<std::int8_t>{}) : func(std::type_identity<std::uint8_t>{});
            case 2: return is_signed ? func(std::type_identity<std::int16_t>{}) : func(std::type_identity<std::uint16_t>{});
            case 4: return is_signed ? func(std::type_identity<std::int32_t>{}) : func(std::type_identity<std::uint32_t>{});
            case 8: return is_signed ? func(std::type_identity<std::int64_t>{}) : func(std::type_identity<std::uint64_t>{});
            default:
                PyErr_SetString(PyExc_ValueError, "disp_size must be 1, 2, 4, or 8");
                return nullptr;
        }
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
        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto* target = resolve_result(begin + pos, as_address{ static_cast<std::ptrdiff_t>(offset) });
        PyBuffer_Release(&view);
        return PyLong_FromSsize_t(static_cast<Py_ssize_t>(target - begin));
    }

    static PyObject* py_resolve_offset(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pos", "base", "offset", nullptr };
        Py_buffer view{};
        Py_ssize_t pos = 0;
        Py_ssize_t base = 0;
        Py_ssize_t offset = 0;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*n|nn", const_cast<char**>(kwlist),
                                         &view, &pos, &base, &offset)) {
            return nullptr;
        }
        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const std::ptrdiff_t diff = resolve_result(
            begin + pos, as_offset{ begin + base, static_cast<std::ptrdiff_t>(offset) });
        PyBuffer_Release(&view);
        return PyLong_FromSsize_t(static_cast<Py_ssize_t>(diff));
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
        if (disp_offset < 0 || instr_size < 0) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_ValueError, "disp_offset and instr_size must be >= 0");
            return nullptr;
        }

        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto* cursor = begin + pos;
        PyObject* ret = with_disp_type(disp_size, is_signed != 0, [&]<typename D>(std::type_identity<D>) -> PyObject*
        {
            const auto* target = resolve_result(
                cursor, as_relative<D>{
                static_cast<std::ptrdiff_t>(offset),
                    static_cast<std::size_t>(disp_offset),
                    static_cast<std::size_t>(instr_size) });
            return PyLong_FromSsize_t(static_cast<Py_ssize_t>(target - begin));
        });
        PyBuffer_Release(&view);
        return ret;
    }

    static PyObject* py_resolve_value(PyObject* /*self*/, PyObject* args, PyObject* kwargs)
    {
        static const char* kwlist[] = { "data", "pos", "fmt", "offset", nullptr };
        Py_buffer view{};
        Py_ssize_t pos = 0;
        const char* fmt = "u32";
        Py_ssize_t fmt_len = 3;
        Py_ssize_t offset = 0;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*n|s#n", const_cast<char**>(kwlist),
                                         &view, &pos, &fmt, &fmt_len, &offset)) {
            return nullptr;
        }
        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto* cursor = begin + pos;
        const auto fmt_sv = std::string_view(fmt, static_cast<std::size_t>(fmt_len));
        PyObject* ret = with_value_type(fmt_sv, [&]<typename V>(std::type_identity<V>) -> PyObject*
        {
            return to_py_value(resolve_result(cursor, as_value<V>{ static_cast<std::ptrdiff_t>(offset) }));
        });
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

        if (length < 0) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_ValueError, "length must be >= 0");
            return nullptr;
        }

        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto span = resolve_result(
            begin + pos, as_bytes{ static_cast<std::ptrdiff_t>(offset), static_cast<std::size_t>(length) });
        PyObject* ret = PyBytes_FromStringAndSize(reinterpret_cast<const char*>(span.data()),
                                                  static_cast<Py_ssize_t>(span.size()));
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

        if (max_len < 0) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_ValueError, "max_len must be >= 0");
            return nullptr;
        }

        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const std::string_view sv = resolve_result(
            begin + pos, as_string{ static_cast<std::ptrdiff_t>(offset), static_cast<std::size_t>(max_len) });
        PyObject* ret = PyBytes_FromStringAndSize(sv.data(), static_cast<Py_ssize_t>(sv.size()));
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

        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "y*n|s#nnnnp", const_cast<char**>(kwlist),
                                         &view, &pos, &fmt, &fmt_len, &offset, &disp_offset, &instr_size, &disp_size, &is_signed)) {
            return nullptr;
        }

        if (disp_offset < 0 || instr_size < 0) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_ValueError, "disp_offset and instr_size must be >= 0");
            return nullptr;
        }

        const auto* begin = static_cast<const std::uint8_t*>(view.buf);
        const auto* cursor = begin + pos;
        const auto fmt_sv = std::string_view(fmt, static_cast<std::size_t>(fmt_len));

        PyObject* ret = with_value_type(fmt_sv, [&]<typename V>(std::type_identity<V>) -> PyObject*
        {
            return with_disp_type(disp_size, is_signed != 0, [&]<typename D>(std::type_identity<D>) -> PyObject*
            {
                return to_py_value(resolve_result(
                    cursor, as_relative_value<V, D>{
                    static_cast<std::ptrdiff_t>(offset),
                        static_cast<std::size_t>(disp_offset),
                        static_cast<std::size_t>(instr_size) }));
            });
        });

        PyBuffer_Release(&view);
        return ret;
    }

    static PyObject* py_parser_pattern(PyObject* /*self*/, PyObject* arg)
    {
        Py_ssize_t len = 0;
        const char* str = PyUnicode_AsUTF8AndSize(arg, &len);
        if (!str) {
            return nullptr;
        }

        std::vector<std::uint16_t> words;
        if (parser_pattern(std::string_view(str, static_cast<std::size_t>(len)), words) || words.empty()) {
            PyErr_SetString(PyExc_ValueError, "invalid or empty hex pattern");
            return nullptr;
        }

        PyObject* list = PyList_New(static_cast<Py_ssize_t>(words.size()));
        if (!list) {
            return nullptr;
        }

        for (std::size_t i = 0; i < words.size(); ++i)
        {
            PyObject* item = PyLong_FromUnsignedLong(words[i]);
            if (!item) {
                Py_DECREF(list);
                return nullptr;
            }
            PyList_SetItem(list, static_cast<Py_ssize_t>(i), item); // steals ref
        }
        return list;
    }

    static PyMethodDef libhit_methods[] = {
        { "parser_pattern", py_parser_pattern, METH_O,
          "parser_pattern(pattern) -> list[int]\n"
          "Parse a hex signature string into 16-bit (mask << 8 | value) words." },
        { "search_pattern", reinterpret_cast<PyCFunction>(py_search_pattern), METH_VARARGS | METH_KEYWORDS,
          "search_pattern(data, pattern, index=None, mode=auto, filter=None) -> int | None\n"
          "Find a hex pattern offset in a contiguous bytes-like object.\n"
          "When filter is given and index is None, index defaults to 0." },
        { "search_pattern_range", reinterpret_cast<PyCFunction>(py_search_pattern_range), METH_VARARGS | METH_KEYWORDS,
          "search_pattern_range(start, end, pattern, index=None, offset=0, size=0, type=match_address, filter=None, mode=auto) -> tuple[bool, int | None]\n"
          "Scan a readable half-open raw address range [start, end).\n"
          "Returns (True, value_or_abs_address) on hit or (False, None) on miss/invalid pattern." },
        { "resolve_address", reinterpret_cast<PyCFunction>(py_resolve_address), METH_VARARGS | METH_KEYWORDS,
          "resolve_address(data, pos, offset=0) -> int\n"
          "Resolve match offset via C++ resolve_result(as_address)." },
        { "resolve_offset", reinterpret_cast<PyCFunction>(py_resolve_offset), METH_VARARGS | METH_KEYWORDS,
          "resolve_offset(data, pos, base=0, offset=0) -> int\n"
          "Resolve (pos + offset) - base via C++ resolve_result(as_offset)." },
        { "resolve_relative", reinterpret_cast<PyCFunction>(py_resolve_relative), METH_VARARGS | METH_KEYWORDS,
          "resolve_relative(data, pos, offset=0, disp_offset=1, instr_size=5, disp_size=4, signed=True) -> int\n"
          "Resolve a relative jump/call target offset." },
        { "resolve_value", reinterpret_cast<PyCFunction>(py_resolve_value), METH_VARARGS | METH_KEYWORDS,
          "resolve_value(data, pos, fmt='u32', offset=0) -> int | float\n"
          "Read a typed scalar value at pos + offset." },
        { "resolve_bytes", reinterpret_cast<PyCFunction>(py_resolve_bytes), METH_VARARGS | METH_KEYWORDS,
          "resolve_bytes(data, pos, length, offset=0) -> bytes\n"
          "Read fixed-length bytes at pos + offset." },
        { "resolve_string", reinterpret_cast<PyCFunction>(py_resolve_string), METH_VARARGS | METH_KEYWORDS,
          "resolve_string(data, pos, offset=0, max_len=0) -> bytes\n"
          "Read null-terminated or bounded bytes string." },
        { "resolve_relative_value", reinterpret_cast<PyCFunction>(py_resolve_relative_value), METH_VARARGS | METH_KEYWORDS,
          "resolve_relative_value(data, pos, fmt='u32', offset=0, disp_offset=1, instr_size=5, disp_size=4, signed=True) -> int | float\n"
          "Resolve a relative target and read a typed scalar value there." },
        { nullptr, nullptr, 0, nullptr }
    };

    static bool add_int_const(PyObject* m, const char* name, long value)
    {
        return PyModule_AddIntConstant(m, name, value) == 0;
    }

    static PyModuleDef libhit_module = {
        PyModuleDef_HEAD_INIT,
        "libhit",
        "Fast C++20 SIMD hex pattern matching library (Python 3.11+ Limited API / abi3).\n"
        "GitHub: https://github.com/0xddddddddd/libhit\n"
        "Platforms: Windows (x86/x64/ARM64), Linux (x86_64/aarch64/armv7l).\n\n"
        "Features:\n"
        "  - Zero-copy buffer protocol input (bytes, bytearray, memoryview, mmap).\n"
        "  - SIMD tail-safe scanning (no padding past buffer end required).\n"
        "  - Runtime ISA auto-selection (auto/scalar/sse2/sse41/avx2/avx512/neon)\n"
        "    with CPU support validation (raises RuntimeError if unsupported).\n"
        "  - GIL released during scanning; re-acquired only inside filter callbacks.\n"
        "  - Python filter callbacks with automatic index=0 default when index is None,\n"
        "    early stop on truthy return, and exception propagation.\n"
        "  - Raw address-range scanning via search_pattern_range(start, end, ...).\n"
        "  - Pattern parsing via parser_pattern(pattern) -> list[int].\n"
        "  - Direct bindings for C++ resolve_result() helpers: resolve_address,\n"
        "    resolve_offset, resolve_relative, resolve_value, resolve_bytes,\n"
        "    resolve_string, and resolve_relative_value.\n\n"
        "Notes:\n"
        "  - Patterns require at least two exact-byte anchors (e.g. '48 8B', not '??').\n"
        "  - resolve_* matches C++ behavior with NO bounds checking; callers must ensure\n"
        "    read ranges are valid (resolve_string with max_len=0 scans until '\\0').\n"
        "  - search_pattern_range requires [start, end) to be valid, readable memory;\n"
        "    post-match reads for match_constant/match_imm are clipped to [start, end).\n"
        "  - Because the GIL is released during scans, do not mutate a scanned buffer\n"
        "    (e.g. bytearray) concurrently from another thread.",
        -1,
        libhit_methods
    };
} // namespace

PyMODINIT_FUNC PyInit_libhit(void)
{
    PyObject* m = PyModule_Create(&libhit_module);
    if (!m) return nullptr;

    if (!add_int_const(m, "match_constant", static_cast<long>(match_constant)) ||
        !add_int_const(m, "match_imm", static_cast<long>(match_imm)) ||
        !add_int_const(m, "match_address", static_cast<long>(match_address)) ||
        !add_int_const(m, "auto", static_cast<long>(match_mode::auto_select)) ||
        !add_int_const(m, "scalar", static_cast<long>(match_mode::scalar))
#if HEXMATCH_HAS_SSE2
        || !add_int_const(m, "sse2", static_cast<long>(match_mode::sse2))
#endif
#if HEXMATCH_HAS_SSE41
        || !add_int_const(m, "sse41", static_cast<long>(match_mode::sse41))
#endif
#if HEXMATCH_HAS_AVX2
        || !add_int_const(m, "avx2", static_cast<long>(match_mode::avx2))
#endif
#if HEXMATCH_HAS_AVX512
        || !add_int_const(m, "avx512", static_cast<long>(match_mode::avx512))
#endif
#if HEXMATCH_HAS_NEON
        || !add_int_const(m, "neon", static_cast<long>(match_mode::neon))
#endif
        ) {
        Py_DECREF(m);
        return nullptr;
    }
    return m;
}