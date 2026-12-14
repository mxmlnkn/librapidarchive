# cython: annotation_typing=False
# Cython must not interpret the Python annotations below as C type declarations; they are
# documentation for the public API and must stay Python annotations.
"""
Cython wrapper for the ParallelGzipReader C++ class.
"""

from libc.stdlib cimport malloc, free
from libc.stdint cimport uint8_t, uint32_t, uint64_t, uintmax_t
from libc.stdio cimport SEEK_SET
from libcpp.string cimport string
from libcpp.map cimport map
from libcpp.unordered_map cimport unordered_map
from libcpp.optional cimport optional
from libcpp cimport bool
from cpython.buffer cimport PyObject_GetBuffer, PyBuffer_Release, PyBUF_WRITABLE, PyBUF_C_CONTIGUOUS
from cpython.bytes cimport PyBytes_FromStringAndSize, PyBytes_AS_STRING
from cpython.pyport cimport PY_SSIZE_T_MAX
from cpython.ref cimport PyObject
from cpython.unicode cimport PyUnicode_AsUTF8AndSize

import builtins
import enum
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

# We need to ensure that zlib.h is the very first import, or else ZLIB_SYMBOL_PREFIX will wreak havoc because
# the defines for 'crc32' will also replace stuff such as footer.crc32 but not the declaration!
cdef extern from "zlib.h":
    pass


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
        elif isinstance(file, str) and hasattr(file, 'encode'):
            # Note that BytesIO also is an instance of str but fortunately has no encode method!
            self.bz2reader = new BZ2Reader(<string>_fsencodePath(file))
        elif isinstance(file, os.PathLike):
            self.bz2reader = new BZ2Reader(<string>_fsencodePath(file))
        else:
            raise ValueError("Expected file name string, file descriptor integer, or file-like object!")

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
        if parallelization < 0:
            raise ValueError(f"Parallelization argument must not be negative, got {parallelization}!")

        if isinstance(file, int):
            self.bz2reader = new ParallelBZ2Reader(<int>file, <int>parallelization)
        elif _hasValidFileno(file):
            self.bz2reader = new ParallelBZ2Reader(<int>file.fileno(), <int>parallelization)
        elif _isFileObject(file):
            self.bz2reader = new ParallelBZ2Reader(<PyObject*>file, <int>parallelization)
        elif isinstance(file, bytes):
            self.bz2reader = new ParallelBZ2Reader(<string>_fsencodePath(file), <int>parallelization)
        elif isinstance(file, str) and hasattr(file, 'encode'):
            # Note that BytesIO also is an instance of str but fortunately has no encode method!
            self.bz2reader = new ParallelBZ2Reader(<string>_fsencodePath(file), <int>parallelization)
        elif isinstance(file, os.PathLike):
            self.bz2reader = new ParallelBZ2Reader(<string>_fsencodePath(file), <int>parallelization)
        else:
            raise ValueError("Expected file name string, file descriptor integer, or file-like object!")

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


cdef extern from "tools/rapidgzip.cpp":
    int rapidgzipCLI(int, char**) except +

cdef extern from "rapidgzip/IndexFileFormat.hpp":
    cpdef enum class IndexFormat:
        INDEXED_GZIP,
        GZTOOL,
        GZTOOL_WITH_LINES,

cdef extern from "rapidgzip/ParallelGzipReader.hpp" namespace "rapidgzip":
    cpdef enum class IOReadMethod(uint8_t):
        SEQUENTIAL,
        PREAD,
        LOCKED_READ_AND_SEEK,

    cppclass ChunkData

    cppclass ParallelGzipReader[ChunkData]:
        ParallelGzipReader(string, size_t, uint64_t, IOReadMethod) except +
        ParallelGzipReader(int, size_t, uint64_t, IOReadMethod) except +
        ParallelGzipReader(PyObject*, size_t, uint64_t, IOReadMethod) except +

        bool eof() except +
        bool seekable() except +
        void close() except +
        bool closed() except +
        uintmax_t seek(lli, int) except +
        uintmax_t tell() except +
        optional[uintmax_t] size() except +

        uintmax_t tellCompressed() except +
        size_t read(int, char*, size_t) except +
        bool blockOffsetsComplete() except +
        map[uint64_t, uint64_t] blockOffsets() except +
        map[uint64_t, uint64_t] availableBlockOffsets() except +
        void setStatisticsEnabled(bool) except +
        void setShowProfileOnDestruction(bool) except +
        void importIndex(PyObject*) except +
        void exportIndex(PyObject*, IndexFormat) except +
        void joinThreads() except +
        string fileTypeAsString() except +

        void setDeflateStreamCRC32s(unordered_map[uint64_t, uint32_t]) except +
        void addDeflateStreamCRC32(uint64_t, uint32_t) except +

    # To be used as template argument for ParallelGzipReader to avoid triggering the Cython
    # error message about template arguments being of an unknown type (because it is a value).
    # Must be inside an "extern" section or else Cython will try to generate a struct named
    # "true", which does not compile.
    cdef cppclass TrueValue "true":
        pass
    cdef cppclass RapidgzipChunkData "rapidgzip::ChunkData":
        pass

cdef extern from "rapidgzip/gzip/format.hpp" namespace "rapidgzip":
    string determineFileTypeAsString(PyObject*) except +

cdef extern from "rapidgzip/rapidgzip.hpp" namespace "rapidgzip":
    string VERSION_STRING


cdef class _RapidgzipFile():
    cdef ParallelGzipReader[RapidgzipChunkData]* gzipReader

    def __cinit__(
        self,
        file: FileOrPath,
        *,  # Force named arguments
        parallelization: int,
        chunk_size: int = 4 * 1024 * 1024,
        io_read_method: IOReadMethod = IOReadMethod.PREAD,
        verbose: bool = False,
    ):
        """
        file : can be a file path, a file descriptor, or a file object
               with suitable read, seekable, seek, tell methods.
        """
        # This should be done before any error handling because we cannot initialize members in-place in Cython!
        # nullptr exists but does not work: https://github.com/cython/cython/issues/3314
        self.gzipReader = NULL

        if not isinstance(parallelization, int):
            raise TypeError(f"Parallelization argument must be an integer not '{parallelization}'!")
        if parallelization < 0:
            raise ValueError(f"Parallelization argument must not be negative, got {parallelization}!")

        if isinstance(file, int):
            self.gzipReader = new ParallelGzipReader[RapidgzipChunkData](
                <int>file, <size_t>parallelization, <uint64_t>chunk_size, <IOReadMethod>io_read_method
            )
        elif _hasValidFileno(file):
            self.gzipReader = new ParallelGzipReader[RapidgzipChunkData](
                <int>file.fileno(), <size_t>parallelization, <uint64_t>chunk_size, <IOReadMethod>io_read_method
            )
        elif _isFileObject(file):
            self.gzipReader = new ParallelGzipReader[RapidgzipChunkData](
                <PyObject*>file, <size_t>parallelization, <uint64_t>chunk_size, <IOReadMethod>io_read_method
            )
        elif isinstance(file, bytes):
            self.gzipReader = new ParallelGzipReader[RapidgzipChunkData](
                <string>_fsencodePath(file), <size_t>parallelization, <uint64_t>chunk_size, <IOReadMethod>io_read_method
            )
        elif isinstance(file, str) and hasattr(file, 'encode'):
            # Note that BytesIO also is an instance of str but fortunately has no encode method!
            self.gzipReader = new ParallelGzipReader[RapidgzipChunkData](
                <string>_fsencodePath(file), <size_t>parallelization, <uint64_t>chunk_size, <IOReadMethod>io_read_method
            )
        elif isinstance(file, os.PathLike):
            self.gzipReader = new ParallelGzipReader[RapidgzipChunkData](
                <string>_fsencodePath(file), <size_t>parallelization, <uint64_t>chunk_size, <IOReadMethod>io_read_method
            )

        if self.gzipReader == NULL:
            raise ValueError("Expected file name string, file descriptor integer, or file-like object!")

        self.gzipReader.setStatisticsEnabled(verbose);
        self.gzipReader.setShowProfileOnDestruction(verbose);


    def __init__(self, *args, **kwargs):
        pass

    def __dealloc__(self):
        # Do not call close() here: it queries closed(), which needs the GIL through SharedFileReader.
        # During interpreter shutdown that aborts the process. The C++ destructor closes the reader.
        if self.gzipReader:
            del self.gzipReader
            self.gzipReader = NULL

    def close(self) -> None:
        # ParallelGzipReader::close() is idempotent. Avoid closed(), which takes the GIL through
        # SharedFileReader and aborts during interpreter shutdown.
        if self.gzipReader != NULL:
            self.gzipReader.close()

    def closed(self) -> bool:
        return self.gzipReader == NULL or self.gzipReader.closed()

    def seekable(self) -> bool:
        return self.gzipReader != NULL and self.gzipReader.seekable()

    def readinto(self, bytes_like: WritableBuffer) -> int:
        if not self.gzipReader:
            raise Exception("Invalid file object!")

        bytes_count = 0

        cdef Py_buffer buffer
        if PyObject_GetBuffer(bytes_like, &buffer, PyBUF_WRITABLE | PyBUF_C_CONTIGUOUS) < 0:
            return -1
        try:
            if self.gzipReader:
                bytes_count = self.gzipReader.read(-1, <char*>buffer.buf, <size_t>buffer.len)
        finally:
            PyBuffer_Release(&buffer)

        return bytes_count

    def seek(self, offset: int, whence: int = io.SEEK_SET) -> int:
        if not self.gzipReader:
            raise Exception("Invalid file object!")
        return self.gzipReader.seek(offset, whence)

    def tell(self) -> int:
        if not self.gzipReader:
            raise Exception("Invalid file object!")
        return self.gzipReader.tell()

    def size(self) -> Optional[int]:
        """Return the uncompressed size in bytes, or None if it is not known yet."""
        if not self.gzipReader:
            raise Exception("Invalid file object!")
        result = self.gzipReader.size()
        return result.value() if result.has_value() else None

    def tell_compressed(self) -> int:
        if not self.gzipReader:
            raise Exception("Invalid file object!")
        return self.gzipReader.tellCompressed()

    def block_offsets_complete(self) -> bool:
        if not self.gzipReader:
            raise Exception("Invalid file object!")
        return self.gzipReader.blockOffsetsComplete()

    def block_offsets(self) -> Dict[int, int]:
        if not self.gzipReader:
            raise Exception("Invalid file object!")
        return self.gzipReader.blockOffsets()

    def available_block_offsets(self) -> Dict[int, int]:
        if not self.gzipReader:
            raise Exception("Invalid file object!")
        return self.gzipReader.availableBlockOffsets()

    def import_index(self, file: IndexFile) -> None:
        if not self.gzipReader:
            raise Exception("Invalid file object!")

        if isinstance(file, (str, os.PathLike)):
            with builtins.open(file, "rb") as fileObject:
                return self.gzipReader.importIndex(<PyObject*>fileObject)
        return self.gzipReader.importIndex(<PyObject*>file)

    def export_index(self, file: IndexFile, index_format: IndexFormat = IndexFormat.INDEXED_GZIP) -> None:
        if not self.gzipReader:
            raise Exception("Invalid file object!")

        if isinstance(file, (str, os.PathLike)):
            with builtins.open(file, "wb") as fileObject:
                return self.gzipReader.exportIndex(<PyObject*>fileObject, index_format)
        return self.gzipReader.exportIndex(<PyObject*>file, index_format)

    def join_threads(self) -> None:
        if self.gzipReader:
            return self.gzipReader.joinThreads()

    def readall(self) -> Optional[bytes]:
        if not self.gzipReader:
            return None

        cdef optional[uintmax_t] totalSize = self.gzipReader.size()
        if not totalSize:
            return None

        cdef uintmax_t current = self.gzipReader.tell()
        cdef uintmax_t remaining = totalSize.value() - current if current < totalSize.value() else 0
        if remaining == 0:
            return b''

        if remaining > <uintmax_t>PY_SSIZE_T_MAX:
            raise OverflowError(
                f"Cannot allocate {remaining} bytes for readall() because it exceeds Py_ssize_t!"
            )
        result = PyBytes_FromStringAndSize(NULL, <Py_ssize_t>remaining)
        cdef char* data = PyBytes_AS_STRING(result)
        cdef uintmax_t offset = 0
        cdef uintmax_t nBytesRead = 0
        while offset < remaining:
            nBytesRead = self.gzipReader.read(-1, data + offset, remaining - offset)
            if nBytesRead == 0:
                break
            offset += nBytesRead

        if offset == remaining:
            return result
        return result[:offset]

    def file_type(self) -> Optional[str]:
        if self.gzipReader:
            return self.gzipReader.fileTypeAsString().decode()

    def set_deflate_stream_crc32s(self, crc32s: Dict[int, int]) -> None:
        if self.gzipReader:
            self.gzipReader.setDeflateStreamCRC32s(crc32s)

    def add_deflate_stream_crc32(self, end_of_stream_offset_in_bytes: int, crc32: int) -> None:
        if self.gzipReader:
            self.gzipReader.addDeflateStreamCRC32(end_of_stream_offset_in_bytes, crc32)


# Extra class because cdefs are not visible from outside but cdef class can't inherit from io.BufferedIOBase
# ParallelGzipReader has its own internal buffer. Using io.BufferedReader is not necessary and might even
# worsen performance for access from parallel processes because it will always try to rebuffer the new seemingly
# random access while the internal cache is able to keep multiple buffers for different offsets.
# Using io.BufferedReader degraded performance by almost 2x for the test case of calculating the CRC32 four times
# using four parallel find | xarg crc32 instances for a file containing 10k files with each 1 MiB of base64 data.
class RapidgzipFile(io.RawIOBase):
    def __init__(
        self,
        filename: FileOrPath,
        parallelization: int = 0,
        *,  # Force named arguments
        chunk_size: int = 4 * 1024 * 1024,
        io_read_method: IOReadMethod = IOReadMethod.PREAD,
        verbose: bool = False,
    ) -> None:
        self.gzipReader = _RapidgzipFile(
            filename,
            parallelization=parallelization,
            chunk_size=chunk_size,
            io_read_method=io_read_method,
            verbose=verbose,
        )
        self.name = filename if isinstance(filename, str) else ""
        self.mode = 'rb'

        self.readinto = self.gzipReader.readinto
        self.seek     = self.gzipReader.seek
        self.tell     = self.gzipReader.tell
        self.seekable = self.gzipReader.seekable

        self.tell_compressed         = self.gzipReader.tell_compressed
        self.block_offsets           = self.gzipReader.block_offsets
        self.export_index            = self.gzipReader.export_index
        self.import_index            = self.gzipReader.import_index
        self.block_offsets_complete  = self.gzipReader.block_offsets_complete
        self.available_block_offsets = self.gzipReader.available_block_offsets
        self.size                    = self.gzipReader.size

        if hasattr(self.gzipReader, 'join_threads'):
            self.join_threads = self.gzipReader.join_threads
        if hasattr(self.gzipReader, 'file_type'):
            self.file_type = self.gzipReader.file_type

        self.set_deflate_stream_crc32s = self.gzipReader.set_deflate_stream_crc32s
        self.add_deflate_stream_crc32 = self.gzipReader.add_deflate_stream_crc32

        # IOBase provides sane default implementations for read, readline, readlines, ...

    def read(self, size: Optional[int] = -1) -> bytes:
        if size is None:
            size = -1
        if size < 0:
            return self.readall()
        return super().read(size)

    def readall(self) -> Optional[bytes]:
        # io.RawIOBase.readall uses io.DEFAULT_BUFFER_SIZE (8 KiB) chunks. See
        # https://github.com/python/cpython/issues/85624. Preallocate the known size instead.
        result = self.gzipReader.readall()
        if result is not None:
            return result

        # The size is unknown, e.g., for a pipe. Avoid RawIOBase.readall's 8 KiB chunk size.
        chunks = []
        buffer = bytearray(4 * 1024 * 1024)
        while True:
            nBytesRead = self.readinto(buffer)
            if not nBytesRead:
                break
            chunks.append(bytes(buffer[:nBytesRead]))
        return b''.join(chunks)

    def close(self) -> None:
        # A failed __init__ may leave this object without a reader. RawIOBase.__del__ then calls close().
        if getattr(self, 'gzipReader', None) is None:
            return
        if self.closed:
            return
        super().close()
        self.gzipReader.close()

    def readable(self) -> bool:
        return True

    def peek(self, size: int = 0) -> bytes:
        oldOffset = self.tell()
        try:
            result = self.read(size)
        finally:
            self.seek(oldOffset)
        return result


def open(filename: FileOrPath, parallelization: int = 0, verbose: bool = False) -> RapidgzipFile:
    """
    filename: can be a file path, a file descriptor, or a file object
              with suitable read, seekable, seek, and tell methods.
    """
    return RapidgzipFile(filename, parallelization=parallelization, verbose=verbose)


def determineFileType(fileOrPath: FileOrPath) -> str:
    if isinstance(fileOrPath, int):
        # A file descriptor passed in by the caller must stay open.
        with builtins.open(fileOrPath, "rb", closefd=False) as file:
            return determineFileTypeAsString(<PyObject*>file).decode()
    if isinstance(fileOrPath, (bytes, str, os.PathLike)):
        with builtins.open(fileOrPath, "rb") as file:
            return determineFileTypeAsString(<PyObject*>file).decode()
    if _isFileObject(fileOrPath):
        return determineFileTypeAsString(<PyObject*>fileOrPath).decode()
    raise ValueError("Expected file name string, file descriptor integer, or file-like object!")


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

        return rapidgzipCLI(<int>len(args), cargs)
    finally:
        free(cargs)


def ibzip2_cli() -> None:
    args = sys.argv
    cdef char** cargs = NULL
    cdef Py_ssize_t argLength

    try:
        cargs = <char**> malloc(len(args) * sizeof(char*))
        if cargs == NULL:
            raise MemoryError()

        for i, arg in enumerate(args):
            cargs[i] = <char*>PyUnicode_AsUTF8AndSize(arg, &argLength)
            if cargs[i] == NULL:
                raise

        return ibzip2CLI(<int>len(args), cargs)
    finally:
        free(cargs)


__version__ = VERSION_STRING.decode()
