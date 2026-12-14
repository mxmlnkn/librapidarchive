# cython: annotation_typing=False
# Cython must not interpret the Python annotations below as C type declarations; they are
# documentation for the public API and must stay Python annotations.
"""
Cython wrapper for the BZ2Reader and ParallelBZ2Reader C++ classes.
"""

from libc.stdlib cimport malloc, free
from libc.stdint cimport uint64_t, uintmax_t
from libc.stdio cimport SEEK_SET
from libcpp.string cimport string
from libcpp.map cimport map
from libcpp.optional cimport optional
from libcpp cimport bool
from cpython.buffer cimport PyObject_GetBuffer, PyBuffer_Release, PyBUF_WRITABLE, PyBUF_C_CONTIGUOUS
from cpython.ref cimport PyObject
from cpython.unicode cimport PyUnicode_AsUTF8AndSize

import builtins
import io
import os
import sys
from typing import Any, Dict, IO, Optional, Union

ctypedef (long long int) lli

# File arguments accept file names, file descriptors, and binary file objects.
FileOrPath = Union[int, str, bytes, os.PathLike, IO[bytes]]
# readinto requires a writable, C-contiguous buffer.
WritableBuffer = Union[bytearray, memoryview]
# Index files are file names or binary file objects.
IndexFile = Union[str, os.PathLike, IO[bytes]]


cdef extern from "tools/ibzip2.cpp":
    int ibzip2CLI(int, char**) except +

cdef extern from "indexed_bzip2/BZ2Reader.hpp":
    cppclass BZ2Reader:
        BZ2Reader(int) except +
        BZ2Reader(string) except +
        BZ2Reader(PyObject*) except +

        bool eof() except +
        bool seekable() except +
        void close() except +
        bool closed() except +
        uintmax_t seek(lli, int) except +
        uintmax_t tell() except +
        optional[uintmax_t] size() except +

        uintmax_t tellCompressed() except +
        uintmax_t read(int, char*, uintmax_t) except +
        bool blockOffsetsComplete() except +
        map[uint64_t, uint64_t] blockOffsets() except +
        map[uint64_t, uint64_t] availableBlockOffsets() except +
        void setBlockOffsets(map[uint64_t, uint64_t]) except +
        void importIndex(PyObject*) except +
        void exportIndex(PyObject*) except +

cdef extern from "indexed_bzip2/ParallelBZ2Reader.hpp":
    cppclass ParallelBZ2Reader:
        ParallelBZ2Reader(string, size_t) except +
        ParallelBZ2Reader(int, size_t) except +
        ParallelBZ2Reader(PyObject*, size_t) except +

        bool eof() except +
        bool seekable() except +
        void close() except +
        bool closed() except +
        uintmax_t seek(lli, int) except +
        uintmax_t tell() except +
        optional[uintmax_t] size() except +

        uintmax_t tellCompressed() except +
        uintmax_t read(int, char*, uintmax_t) except +
        bool blockOffsetsComplete() except +
        map[uint64_t, uint64_t] blockOffsets() except +
        map[uint64_t, uint64_t] availableBlockOffsets() except +
        void setBlockOffsets(map[uint64_t, uint64_t]) except +
        void importIndex(PyObject*) except +
        void exportIndex(PyObject*) except +
        void joinThreads() except +

def _isFileObject(file: Any) -> bool:
    return (
        hasattr(file, 'read') and callable(getattr(file, 'read'))
        and hasattr(file, 'seek') and callable(getattr(file, 'seek'))
        and hasattr(file, 'tell') and callable(getattr(file, 'tell'))
        and hasattr(file, 'seekable') and callable(getattr(file, 'seekable'))
    )

def _hasValidFileno(file: Any) -> bool:
    if not hasattr(file, 'fileno'):
        return False

    try:
        fileno = file.fileno()
        return isinstance(fileno, int) and fileno >= 0
    except Exception:
        return False


def _fsencodePath(file: FileOrPath) -> bytes:
    path = os.fsencode(os.fspath(file))
    if b'\0' in path:
        raise ValueError("embedded null byte in path")
    return path


cdef class _IndexedBzip2File():
    cdef BZ2Reader* bz2reader

    def __cinit__(self, file: FileOrPath):
        """
        file : can be a file path, a file descriptor, or a file object
               with suitable read, seekable, seek, tell methods.
        """
        # This should be done before any error handling because we cannot initialize members in-place in Cython!
        # nullptr exists but does not work: https://github.com/cython/cython/issues/3314
        self.bz2reader = NULL

        if isinstance(file, int):
            self.bz2reader = new BZ2Reader(<int>file)
        elif _hasValidFileno(file):
            self.bz2reader = new BZ2Reader(<int>file.fileno())
        elif _isFileObject(file):
            self.bz2reader = new BZ2Reader(<PyObject*>file)
        elif isinstance(file, bytes):
            self.bz2reader = new BZ2Reader(<string>_fsencodePath(file))
        elif isinstance(file, basestring) and hasattr(file, 'encode'):
            # Note that BytesIO also is an instance of basestring but fortunately has no encode method!
            self.bz2reader = new BZ2Reader(<string>_fsencodePath(file))
        elif isinstance(file, os.PathLike):
            self.bz2reader = new BZ2Reader(<string>_fsencodePath(file))
        else:
            raise Exception("Expected file name string, file descriptor integer, or file-like object for BZ2Reader!")

    def __del__(self):
        if not self.closed():
            self.close()

    def __dealloc__(self):
        del self.bz2reader

    def close(self) -> None:
        if self.bz2reader != NULL and not self.bz2reader.closed():
            self.bz2reader.close()

    def closed(self) -> bool:
        return self.bz2reader == NULL or self.bz2reader.closed()

    def seekable(self) -> bool:
        return self.bz2reader != NULL and self.bz2reader.seekable()

    def readinto(self, bytes_like: WritableBuffer) -> int:
        if not self.bz2reader:
            raise Exception("Invalid file object!")

        bytes_count = 0

        cdef Py_buffer buffer
        if PyObject_GetBuffer(bytes_like, &buffer, PyBUF_WRITABLE | PyBUF_C_CONTIGUOUS) < 0:
            return -1
        try:
            bytes_count = self.bz2reader.read(-1, <char*>buffer.buf, <size_t>buffer.len)
        finally:
            PyBuffer_Release(&buffer)

        return bytes_count

    def seek(self, offset: int, whence: int = io.SEEK_SET) -> int:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.seek(offset, whence)

    def tell(self) -> int:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.tell()

    def size(self) -> Optional[int]:
        """Return the uncompressed size in bytes, or None if it is not known yet."""
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        result = self.bz2reader.size()
        return result.value() if result.has_value() else None

    def tell_compressed(self) -> int:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.tellCompressed()

    def block_offsets_complete(self) -> bool:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.blockOffsetsComplete()

    def block_offsets(self) -> Dict[int, int]:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return <dict>self.bz2reader.blockOffsets()

    def available_block_offsets(self) -> Dict[int, int]:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return <dict>self.bz2reader.availableBlockOffsets()

    def set_block_offsets(self, offsets: Dict[int, int]) -> None:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.setBlockOffsets(offsets)

    def import_index(self, file: IndexFile) -> None:
        if not self.bz2reader:
            raise Exception("Invalid file object!")

        if isinstance(file, (str, os.PathLike)):
            with builtins.open(file, "rb") as fileObject:
                return self.bz2reader.importIndex(<PyObject*>fileObject)
        return self.bz2reader.importIndex(<PyObject*>file)

    def export_index(self, file: IndexFile) -> None:
        if not self.bz2reader:
            raise Exception("Invalid file object!")

        if isinstance(file, (str, os.PathLike)):
            with builtins.open(file, "wb") as fileObject:
                return self.bz2reader.exportIndex(<PyObject*>fileObject)
        return self.bz2reader.exportIndex(<PyObject*>file)


cdef class _IndexedBzip2FileParallel():
    cdef ParallelBZ2Reader* bz2reader

    def __cinit__(self, file: FileOrPath, parallelization: int):
        """
        file : can be a file path, a file descriptor, or a file object
               with suitable read, seekable, seek, tell methods.
        """
        # This should be done before any error handling because we cannot initialize members in-place in Cython!
        # nullptr exists but does not work: https://github.com/cython/cython/issues/3314
        self.bz2reader = NULL

        if not isinstance(parallelization, int):
            raise TypeError(f"Parallelization argument must be an integer not '{parallelization}'!")
        if isinstance(parallelization, int) and parallelization < 0:
            raise ValueError(f"Parallelization argument must not be negative, got {parallelization}!")

        if isinstance(file, int):
            self.bz2reader = new ParallelBZ2Reader(<int>file, <int>parallelization)
        elif _hasValidFileno(file):
            self.bz2reader = new ParallelBZ2Reader(<int>file.fileno(), <int>parallelization)
        elif _isFileObject(file):
            self.bz2reader = new ParallelBZ2Reader(<PyObject*>file, <int>parallelization)
        elif isinstance(file, bytes):
            self.bz2reader = new ParallelBZ2Reader(<string>_fsencodePath(file), <int>parallelization)
        elif isinstance(file, basestring) and hasattr(file, 'encode'):
            # Note that BytesIO also is an instance of basestring but fortunately has no encode method!
            self.bz2reader = new ParallelBZ2Reader(<string>_fsencodePath(file), <int>parallelization)
        elif isinstance(file, os.PathLike):
            self.bz2reader = new ParallelBZ2Reader(<string>_fsencodePath(file), <int>parallelization)
        else:
            raise Exception("Expected file name string, file descriptor integer, "
                            "or file-like object for ParallelBZ2Reader!")


    def __init__(self, *args, **kwargs):
        pass

    def __dealloc__(self):
        self.close()
        del self.bz2reader

    def close(self) -> None:
        if self.bz2reader != NULL and not self.bz2reader.closed():
            self.bz2reader.close()

    def closed(self) -> bool:
        return self.bz2reader == NULL or self.bz2reader.closed()

    def seekable(self) -> bool:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader != NULL and self.bz2reader.seekable()

    def readinto(self, bytes_like: WritableBuffer) -> int:
        if not self.bz2reader:
            raise Exception("Invalid file object!")

        bytes_count = 0

        cdef Py_buffer buffer
        if PyObject_GetBuffer(bytes_like, &buffer, PyBUF_WRITABLE | PyBUF_C_CONTIGUOUS) < 0:
            return -1
        try:
            bytes_count = self.bz2reader.read(-1, <char*>buffer.buf, <size_t>buffer.len)
        finally:
            PyBuffer_Release(&buffer)

        return bytes_count

    def seek(self, offset: int, whence: int = io.SEEK_SET) -> int:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.seek(offset, whence)

    def tell(self) -> int:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.tell()

    def size(self) -> Optional[int]:
        """Return the uncompressed size in bytes, or None if it is not known yet."""
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        result = self.bz2reader.size()
        return result.value() if result.has_value() else None

    def tell_compressed(self) -> int:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.tellCompressed()

    def block_offsets_complete(self) -> bool:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.blockOffsetsComplete()

    def block_offsets(self) -> Dict[int, int]:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return <dict>self.bz2reader.blockOffsets()

    def available_block_offsets(self) -> Dict[int, int]:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return <dict>self.bz2reader.availableBlockOffsets()

    def set_block_offsets(self, offsets: Dict[int, int]) -> None:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.setBlockOffsets(offsets)

    def import_index(self, file: IndexFile) -> None:
        if not self.bz2reader:
            raise Exception("Invalid file object!")

        if isinstance(file, (str, os.PathLike)):
            with builtins.open(file, "rb") as fileObject:
                return self.bz2reader.importIndex(<PyObject*>fileObject)
        return self.bz2reader.importIndex(<PyObject*>file)

    def export_index(self, file: IndexFile) -> None:
        if not self.bz2reader:
            raise Exception("Invalid file object!")

        if isinstance(file, (str, os.PathLike)):
            with builtins.open(file, "wb") as fileObject:
                return self.bz2reader.exportIndex(<PyObject*>fileObject)
        return self.bz2reader.exportIndex(<PyObject*>file)

    def join_threads(self) -> None:
        if not self.bz2reader:
            raise Exception("Invalid file object!")
        return self.bz2reader.joinThreads()

# Extra class because cdefs are not visible from outside but cdef class can't inherit from io.BufferedIOBase

class IndexedBzip2FileRaw(io.RawIOBase):
    def __init__(self, filename: FileOrPath, parallelization: int = 1) -> None:
        if isinstance(parallelization, int) and parallelization < 0:
            raise ValueError(f"Parallelization argument must not be negative, got {parallelization}!")
        self.bz2reader = _IndexedBzip2File(filename) if parallelization == 1 \
                         else _IndexedBzip2FileParallel(filename, parallelization)
        self.name = filename
        self.mode = 'rb'

        self.readinto = self.bz2reader.readinto
        self.seek     = self.bz2reader.seek
        self.tell     = self.bz2reader.tell
        self.seekable = self.bz2reader.seekable

        if hasattr(self.bz2reader, 'join_threads'):
            self.join_threads = self.bz2reader.join_threads

        # IOBase provides sane default implementations for read, readline, readlines, readall, ...

    def readall(self) -> bytes:
        # io.RawIOBase.readall uses io.DEFAULT_BUFFER_SIZE (8 KiB) chunks, which is far too small for the
        # bzip2 block decoder. See https://github.com/python/cpython/issues/85624. Use a large buffer instead.
        chunks = []
        buffer = bytearray(4 * 1024 * 1024)
        while True:
            nBytesRead = self.readinto(buffer)
            if not nBytesRead:
                break
            chunks.append(bytes(buffer[:nBytesRead]))
        return b''.join(chunks)

    def close(self) -> None:
        if self.closed:
            return
        super().close()
        if getattr(self, 'bz2reader', None) is not None:
            self.bz2reader.close()

    def readable(self) -> bool:
        return True


class IndexedBzip2File(io.BufferedReader):
    def __init__(self, filename: FileOrPath, parallelization: int = 1) -> None:
        if isinstance(parallelization, int) and parallelization < 0:
            raise ValueError(f"Parallelization argument must not be negative, got {parallelization}!")
        fobj = IndexedBzip2FileRaw(filename, parallelization)
        self.bz2reader = fobj.bz2reader

        self.tell_compressed         = self.bz2reader.tell_compressed
        self.block_offsets           = self.bz2reader.block_offsets
        self.set_block_offsets       = self.bz2reader.set_block_offsets
        self.block_offsets_complete  = self.bz2reader.block_offsets_complete
        self.available_block_offsets = self.bz2reader.available_block_offsets
        self.import_index            = self.bz2reader.import_index
        self.export_index            = self.bz2reader.export_index
        self.size                    = self.bz2reader.size

        if hasattr(self.bz2reader, 'join_threads'):
            self.join_threads = self.bz2reader.join_threads

        # Most of the calls like close, seekable, name, mode ... are forwarded to the given raw object
        # by BufferedReader or more specifically _BufferedIOMixin
        super().__init__(fobj, buffer_size=1024**2)


def open(filename: FileOrPath, parallelization: int = 1) -> IndexedBzip2File:
    """
    filename: can be a file path, a file descriptor, or a file object
              with suitable read, seekable, seek, and tell methods.
    """
    return IndexedBzip2File(filename, parallelization)


def cli() -> None:
    args = sys.argv
    cdef char** cargs = NULL
    cdef Py_ssize_t argLength

    try:
        cargs = <char**> malloc(len(args) * sizeof(char*))
        if cargs == NULL:
            raise MemoryError()

        # PyUnicode_AsUTF8AndSize returns a buffer owned by the unicode object. The argv strings stay alive in
        # sys.argv for the whole call, so the pointers remain valid without extra buffer references.
        for i, arg in enumerate(args):
            cargs[i] = <char*>PyUnicode_AsUTF8AndSize(arg, &argLength)
            if cargs[i] == NULL:
                raise

        return ibzip2CLI(<int>len(args), cargs)
    finally:
        free(cargs)


__version__ = '2.0.1'
