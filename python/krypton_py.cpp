#define PY_SSIZE_T_CLEAN
#include <Python.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../krypton.hpp"

namespace {

struct EngineObject {
    PyObject_HEAD
    std::unique_ptr<krypton::Engine> engine;
};

bool extract_bytes(PyObject* obj, std::string& out, const char* label) {
    if (PyUnicode_Check(obj)) {
        Py_ssize_t len = 0;
        const char* ptr = PyUnicode_AsUTF8AndSize(obj, &len);
        if (!ptr) return false;
        out.assign(ptr, static_cast<size_t>(len));
        return true;
    }
    if (PyBytes_Check(obj)) {
        char* ptr = nullptr;
        Py_ssize_t len = 0;
        if (PyBytes_AsStringAndSize(obj, &ptr, &len) < 0) return false;
        out.assign(ptr, static_cast<size_t>(len));
        return true;
    }
    Py_buffer view{};
    if (PyObject_GetBuffer(obj, &view, PyBUF_SIMPLE) == 0) {
        out.assign(static_cast<const char*>(view.buf), static_cast<size_t>(view.len));
        PyBuffer_Release(&view);
        return true;
    }
    PyErr_Format(PyExc_TypeError, "%s must be str, bytes, or bytes-like", label);
    return false;
}

krypton::Engine* require_open(EngineObject* self) {
    if (!self->engine) {
        PyErr_SetString(PyExc_RuntimeError, "Engine is closed");
        return nullptr;
    }
    return self->engine.get();
}

void Engine_dealloc(EngineObject* self) {
    self->engine.reset();
    Py_TYPE(self)->tp_free(reinterpret_cast<PyObject*>(self));
}

PyObject* Engine_new(PyTypeObject* type, PyObject*, PyObject*) {
    auto* self = reinterpret_cast<EngineObject*>(type->tp_alloc(type, 0));
    if (self) {
        new (&self->engine) std::unique_ptr<krypton::Engine>();
    }
    return reinterpret_cast<PyObject*>(self);
}

int Engine_init(EngineObject* self, PyObject* args, PyObject* kwargs) {
    static const char* kwlist[] = {"path", "flush_bytes", nullptr};
    PyObject* path_obj = nullptr;
    Py_ssize_t flush_bytes = static_cast<Py_ssize_t>(4u << 20);
    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "O|n", const_cast<char**>(kwlist),
                                     &path_obj, &flush_bytes)) {
        return -1;
    }
    if (flush_bytes <= 0) {
        PyErr_SetString(PyExc_ValueError, "flush_bytes must be positive");
        return -1;
    }
    PyObject* fspath = PyOS_FSPath(path_obj);
    if (!fspath) return -1;

    std::filesystem::path dir;
#ifdef _WIN32
    Py_ssize_t wlen = 0;
    wchar_t* wptr = PyUnicode_AsWideCharString(fspath, &wlen);
    Py_DECREF(fspath);
    if (!wptr) return -1;
    try {
        dir = std::filesystem::path(std::wstring(wptr, static_cast<size_t>(wlen)));
    } catch (...) {
        PyMem_Free(wptr);
        PyErr_NoMemory();
        return -1;
    }
    PyMem_Free(wptr);
#else
    PyObject* fsbytes = PyUnicode_EncodeFSDefault(fspath);
    Py_DECREF(fspath);
    if (!fsbytes) return -1;
    char* ptr = nullptr;
    Py_ssize_t len = 0;
    if (PyBytes_AsStringAndSize(fsbytes, &ptr, &len) < 0) {
        Py_DECREF(fsbytes);
        return -1;
    }
    dir = std::filesystem::path(std::string(ptr, static_cast<size_t>(len)));
    Py_DECREF(fsbytes);
#endif

    try {
        self->engine = std::make_unique<krypton::Engine>(std::move(dir), static_cast<size_t>(flush_bytes));
    } catch (const std::exception& exc) {
        PyErr_SetString(PyExc_OSError, exc.what());
        return -1;
    }
    return 0;
}

PyObject* Engine_put(EngineObject* self, PyObject* args) {
    auto* db = require_open(self);
    if (!db) return nullptr;
    PyObject* key_obj = nullptr;
    PyObject* val_obj = nullptr;
    if (!PyArg_ParseTuple(args, "OO", &key_obj, &val_obj)) return nullptr;

    std::string key;
    std::string value;
    if (!extract_bytes(key_obj, key, "key") || !extract_bytes(val_obj, value, "value")) {
        return nullptr;
    }
    try {
        Py_BEGIN_ALLOW_THREADS
        db->put(std::move(key), std::move(value));
        Py_END_ALLOW_THREADS
    } catch (const std::exception& exc) {
        PyErr_SetString(PyExc_RuntimeError, exc.what());
        return nullptr;
    }
    Py_RETURN_NONE;
}

PyObject* Engine_put_batch(EngineObject* self, PyObject* arg) {
    auto* db = require_open(self);
    if (!db) return nullptr;

    PyObject* iter = PyObject_GetIter(arg);
    if (!iter) return nullptr;

    krypton::Batch batch;
    PyObject* item = nullptr;
    while ((item = PyIter_Next(iter)) != nullptr) {
        PyObject* seq = PySequence_Fast(item, "each batch entry must be a (key, value) pair");
        Py_DECREF(item);
        if (!seq) {
            Py_DECREF(iter);
            return nullptr;
        }
        if (PySequence_Fast_GET_SIZE(seq) != 2) {
            Py_DECREF(seq);
            Py_DECREF(iter);
            PyErr_SetString(PyExc_ValueError, "each batch entry must contain exactly 2 items");
            return nullptr;
        }
        std::string key;
        std::string value;
        bool ok = extract_bytes(PySequence_Fast_GET_ITEM(seq, 0), key, "key") &&
                  extract_bytes(PySequence_Fast_GET_ITEM(seq, 1), value, "value");
        Py_DECREF(seq);
        if (!ok) {
            Py_DECREF(iter);
            return nullptr;
        }
        batch.emplace_back(std::move(key), std::move(value));
    }
    Py_DECREF(iter);
    if (PyErr_Occurred()) return nullptr;

    try {
        Py_BEGIN_ALLOW_THREADS
        db->put_batch(batch);
        Py_END_ALLOW_THREADS
    } catch (const std::exception& exc) {
        PyErr_SetString(PyExc_RuntimeError, exc.what());
        return nullptr;
    }
    Py_RETURN_NONE;
}

PyObject* Engine_get_impl(EngineObject* self, PyObject* args, PyObject* kwargs, bool default_decode) {
    auto* db = require_open(self);
    if (!db) return nullptr;
    static const char* kwlist[] = {"key", "decode", nullptr};
    PyObject* key_obj = nullptr;
    int decode = default_decode ? 1 : 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "O|p", const_cast<char**>(kwlist),
                                     &key_obj, &decode)) {
        return nullptr;
    }

    std::string key;
    if (!extract_bytes(key_obj, key, "key")) return nullptr;

    std::optional<std::string> found;
    try {
        Py_BEGIN_ALLOW_THREADS
        found = db->get(key);
        Py_END_ALLOW_THREADS
    } catch (const std::exception& exc) {
        PyErr_SetString(PyExc_RuntimeError, exc.what());
        return nullptr;
    }

    if (!found) Py_RETURN_NONE;
    if (decode) {
        return PyUnicode_FromStringAndSize(found->data(), static_cast<Py_ssize_t>(found->size()));
    }
    return PyBytes_FromStringAndSize(found->data(), static_cast<Py_ssize_t>(found->size()));
}

PyObject* Engine_get(EngineObject* self, PyObject* args, PyObject* kwargs) {
    return Engine_get_impl(self, args, kwargs, true);
}

PyObject* Engine_get_bytes(EngineObject* self, PyObject* args) {
    auto* db = require_open(self);
    if (!db) return nullptr;
    PyObject* key_obj = nullptr;
    if (!PyArg_ParseTuple(args, "O", &key_obj)) return nullptr;

    std::string key;
    if (!extract_bytes(key_obj, key, "key")) return nullptr;

    std::optional<std::string> found;
    try {
        Py_BEGIN_ALLOW_THREADS
        found = db->get(key);
        Py_END_ALLOW_THREADS
    } catch (const std::exception& exc) {
        PyErr_SetString(PyExc_RuntimeError, exc.what());
        return nullptr;
    }
    if (!found) Py_RETURN_NONE;
    return PyBytes_FromStringAndSize(found->data(), static_cast<Py_ssize_t>(found->size()));
}

PyObject* Engine_close(EngineObject* self, PyObject*) {
    self->engine.reset();
    Py_RETURN_NONE;
}

PyObject* Engine_enter(EngineObject* self, PyObject*) {
    if (!require_open(self)) return nullptr;
    Py_INCREF(self);
    return reinterpret_cast<PyObject*>(self);
}

PyObject* Engine_exit(EngineObject* self, PyObject*) {
    self->engine.reset();
    Py_RETURN_NONE;
}

PyObject* Engine_replayed(EngineObject* self, void*) {
    auto* db = require_open(self);
    if (!db) return nullptr;
    return PyLong_FromSize_t(db->replayed());
}

PyMethodDef Engine_methods[] = {
    {"put", reinterpret_cast<PyCFunction>(Engine_put), METH_VARARGS,
     "Persist a single key-value pair durably before returning."},
    {"put_batch", reinterpret_cast<PyCFunction>(Engine_put_batch), METH_O,
     "Atomically persist an iterable of (key, value) pairs in one WAL frame."},
    {"get", reinterpret_cast<PyCFunction>(Engine_get), METH_VARARGS | METH_KEYWORDS,
     "Look up a key. Returns a UTF-8 str by default (pass decode=False for bytes), or None."},
    {"get_bytes", reinterpret_cast<PyCFunction>(Engine_get_bytes), METH_VARARGS,
     "Look up a key and return raw bytes, or None if missing."},
    {"close", reinterpret_cast<PyCFunction>(Engine_close), METH_NOARGS,
     "Flush handles and release the database directory lock."},
    {"__enter__", reinterpret_cast<PyCFunction>(Engine_enter), METH_NOARGS, nullptr},
    {"__exit__", reinterpret_cast<PyCFunction>(Engine_exit), METH_VARARGS, nullptr},
    {nullptr, nullptr, 0, nullptr},
};

PyGetSetDef Engine_getset[] = {
    {"replayed", reinterpret_cast<getter>(Engine_replayed), nullptr,
     "Number of WAL entries replayed when this Engine instance opened.", nullptr},
    {nullptr, nullptr, nullptr, nullptr, nullptr},
};

PyTypeObject EngineType = {
    PyVarObject_HEAD_INIT(nullptr, 0)
    "krypton_kv.Engine",
    sizeof(EngineObject),
    0,
    reinterpret_cast<destructor>(Engine_dealloc),
    0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr,
    Py_TPFLAGS_DEFAULT,
    "Single-node C++20 LSM-tree storage engine with CRC32 WAL and blocked KST2 SSTables.",
    nullptr, nullptr, nullptr, 0, nullptr, nullptr,
    Engine_methods,
    nullptr,
    Engine_getset,
    nullptr, nullptr, nullptr, nullptr, 0,
    reinterpret_cast<initproc>(Engine_init),
    nullptr,
    Engine_new,
};

PyModuleDef krypton_module = {
    PyModuleDef_HEAD_INIT,
    "krypton_kv",
    "Python C++20 bindings for the Krypton-KV embedded storage engine.",
    -1,
    nullptr,
};

}  // namespace

PyMODINIT_FUNC PyInit_krypton_kv(void) {
    if (PyType_Ready(&EngineType) < 0) return nullptr;
    PyObject* module = PyModule_Create(&krypton_module);
    if (!module) return nullptr;
    Py_INCREF(&EngineType);
    if (PyModule_AddObject(module, "Engine", reinterpret_cast<PyObject*>(&EngineType)) < 0) {
        Py_DECREF(&EngineType);
        Py_DECREF(module);
        return nullptr;
    }
    PyModule_AddStringConstant(module, "__version__", "0.1.0");
    return module;
}
