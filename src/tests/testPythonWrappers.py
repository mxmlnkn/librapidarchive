#!/usr/bin/env python3
# -*- coding: utf-8 -*-

import array
import bz2
import collections
import concurrent.futures
import faulthandler
import gc
import gzip
import hashlib
import io
import multiprocessing
import os
import pprint
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

if __name__ == '__main__' and __package__ is None:
    sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), '..')))

import numpy as np

faulthandler.enable()


def sha1_160(fileObject, bufferSize=1024 * 1024):
    hasher = hashlib.sha1()
    for data in iter(lambda: fileObject.read(bufferSize), b''):
        hasher.update(data)
    return hasher.digest()


def checkedSeek(fileobj, offset, whence=io.SEEK_SET):
    new_offset = fileobj.seek(offset)
    if whence == io.SEEK_SET:
        assert new_offset == offset, "Returned offset is something different than the given offset!"
        assert fileobj.tell() == offset, "Offset returned by tell is different from the one given to seek!"


def checkDecompressionBytewise(rawFile, decompressedFile, bufferSize):
    # Very slow for some reason! Only use this check if the checksum check fails
    checkedSeek(rawFile, 0)

    decFile = IndexedBzip2File(decompressedFile.name)

    while True:
        oldPos1 = rawFile.tell()
        oldPos2 = decFile.tell()

        data1 = rawFile.read(bufferSize)
        data2 = decFile.read(bufferSize)

        assert (
            rawFile.tell() >= oldPos1 and rawFile.tell() <= oldPos1 + bufferSize
        ), "Read should move the file position!"
        assert (
            decFile.tell() >= oldPos2 and decFile.tell() <= oldPos2 + bufferSize
        ), "Read should move the file position!"

        if data1 != data2:
            print(
                "Data at pos {} ({}) mismatches! After read at pos {} ({}).\nData:\n  {}\n  {}".format(
                    oldPos1, oldPos2, rawFile.tell(), decFile.tell(), data1.hex(), data2.hex()
                )
            )
            print("Block offsets:")
            pprint.pprint(decFile.block_offsets())

            shutil.copyfile(bz2file.name, "bugged-random.bz2")

            raise Exception("Data mismatches!")


def checkDecompression(rawFile, compressedFile, decompressedFile, bufferSize):
    checkedSeek(rawFile, 0)

    sha1 = sha1_160(decompressedFile, bufferSize)
    sha2 = sha1_160(rawFile)

    if sha1 != sha2:
        print("SHA1 mismatches:", sha1.hex(), sha2.hex())
        print("Checking bytewise ...")
        checkDecompressionBytewise(rawFile, compressedFile, bufferSize)
        assert False, "SHA1 mismatch"


def checkSeek(rawFile, decompressedFile, seekPos):
    # Try to read some bytes and compare them. We can without problem specify than 1 bytes even if we are at the end
    # of the file because then it is counted as the maximum bytes to read and the result will be shorter.
    checkedSeek(decompressedFile, seekPos)
    c1 = decompressedFile.read(256)
    assert (
        decompressedFile.tell() >= seekPos and decompressedFile.tell() <= seekPos + 256
    ), "Read should move the file position!"

    checkedSeek(rawFile, seekPos)
    c2 = rawFile.read(256)
    assert rawFile.tell() >= seekPos and rawFile.tell() <= seekPos + 256, "Read should move the file position!"

    if c1 != c2:
        print("Char at pos", seekPos, "from sbzip2:", c1.hex(), "=?=", c2.hex(), "from raw file")

    assert c1 == c2


def writeCompressedFile(data, compressionLevel, encoder):
    rawFile = tempfile.NamedTemporaryFile()
    rawFile.write(data)
    checkedSeek(rawFile, 0)

    # https://docs.python.org/3/library/tempfile.html#tempfile.NamedTemporaryFile
    # > Whether the name can be used to open the file a second time,
    # > while the named temporary file is still open, varies across platforms
    # > (it can be so used on Unix; it cannot on Windows NT or later).
    # The error on Windows will be:
    # > PermissionError: [WinError 32] The process cannot access the file because it is being used by another process

    compressedFile = tempfile.NamedTemporaryFile(delete=False)
    if encoder == 'pybz2':
        compressedFile.write(bz2.compress(data, compressionLevel))
    elif encoder == 'pygzip':
        compressedFile.write(gzip.compress(data, compressionLevel))
    elif encoder == 'pyzlib':
        compressedFile.write(zlib.compress(data, compressionLevel))
    elif encoder == 'pydeflate':
        compressor = zlib.compressobj(wbits=-15)
        compressedFile.write(compressor.compress(data))
        compressedFile.write(compressor.flush())
    elif encoder == 'uncompressed':
        compressedFile.write(data)
    else:
        compressedFile.write(subprocess.check_output([encoder, '-{}'.format(compressionLevel)], input=data))
    checkedSeek(compressedFile, 0)

    compressedFile.close()

    return rawFile, compressedFile


def createRandomCompressedFile(sizeInBytes, compressionLevel, encoder):
    return writeCompressedFile(os.urandom(sizeInBytes), compressionLevel=compressionLevel, encoder=encoder)


def createStripedCompressedFile(sizeInBytes, compressionLevel, encoder, sequenceLength):
    data = b''
    while len(data) < sizeInBytes:
        for char in [b'A', b'B']:
            data += char * min(sequenceLength if sequenceLength else sizeInBytes, sizeInBytes - len(data))

    return writeCompressedFile(data, compressionLevel=compressionLevel, encoder=encoder)


def testArtifactName(parameters):
    return (
        f"failed-{parameters.size}-{parameters.encoder}-{parameters.compressionLevel}-"
        f"{parameters.pattern}-{parameters.patternSize}-{parameters.parallelization}-{parameters.extension}"
    ).replace("None", "none")


def storeFiles(rawFile, compressedFile, name, compressedExtension):
    if rawFile:
        # Copy from the open file object because Windows locks named temporary files while they are open.
        rawFile.flush()
        rawFile.seek(0)
        with open(name, 'wb') as output:
            shutil.copyfileobj(rawFile, output)
        rawFile.close()

    if compressedFile:
        shutil.copyfile(compressedFile.name, f"{name}.{compressedExtension}")

    print(f"Created files {name} and {name}.{compressedExtension} with the failed test")


TestParameters = collections.namedtuple(
    "TestParameters",
    "size encoder compressionLevel pattern patternSize bufferSizes parallelization extension CompressedFile",
)


def testDecompression(parameters):
    if parameters.compressionLevel == 9:  # reduce output
        print("Testing", parameters)

    if parameters.pattern == 'random':
        rawFile, compressedFile = createRandomCompressedFile(
            parameters.size, parameters.compressionLevel, parameters.encoder
        )

    if parameters.pattern == 'sequences':
        rawFile, compressedFile = createStripedCompressedFile(
            parameters.size, parameters.compressionLevel, parameters.encoder, parameters.patternSize
        )

    CompressedFileReader = parameters.CompressedFile

    t0 = time.time()
    for bufferSize in parameters.bufferSizes:
        t1 = time.time()
        if t1 - t0 > 10:
            print("Testing", parameters, "and buffer size", bufferSize)

        try:
            checkDecompression(rawFile, compressedFile, CompressedFileReader(compressedFile.name), bufferSize)
        except Exception as e:
            print("Test for", parameters, "and buffer size", bufferSize, "failed")
            storeFiles(rawFile, compressedFile, testArtifactName(parameters), parameters.extension)
            raise e

    if parameters.size > 0:
        decompressedFile = CompressedFileReader(compressedFile.name, parameters.parallelization)
        for seekPos in np.append(np.random.randint(0, parameters.size), [0, parameters.size - 1]):
            try:
                checkSeek(rawFile, decompressedFile, seekPos)
            except Exception as e:
                print("Test for", parameters, "failed when seeking to", seekPos)
                sb = CompressedFileReader(compressedFile.name)
                sb.read(seekPos)
                print("    Char when doing naive seek:", sb.read(1).hex())

                storeFiles(rawFile, compressedFile, testArtifactName(parameters), parameters.extension)
                raise e

        index = io.BytesIO()
        offsets = []
        if hasattr(decompressedFile, 'export_index'):
            decompressedFile.export_index(index)
        elif hasattr(decompressedFile, 'block_offsets'):
            offsets = decompressedFile.block_offsets()

        # Check seeking after loading offsets
        for seekPos in np.append(np.random.randint(0, parameters.size), [0, parameters.size - 1]):
            try:
                decompressedFile = CompressedFileReader(compressedFile.name, parallelization=parameters.parallelization)
                if hasattr(decompressedFile, 'import_index'):
                    decompressedFile.import_index(index)
                elif hasattr(decompressedFile, 'set_block_offsets'):
                    decompressedFile.set_block_offsets(offsets)
                checkSeek(rawFile, decompressedFile, seekPos)
            except Exception as e:
                print("Test for", parameters, "failed when seeking to", seekPos, "after loading block offsets")
                sb = CompressedFileReader(compressedFile.name)
                sb.read(seekPos)
                print("    Char when doing naive seek:", sb.read(1).hex())
                print("    index.size:", index.seek(0, io.SEEK_END))

                storeFiles(rawFile, compressedFile, testArtifactName(parameters), parameters.extension)
                raise e

        decompressedFile.close()
        assert decompressedFile.closed

    rawFile.close()
    os.remove(compressedFile.name)

    return True


def testBzip2IndexImportSeekToStart():
    data = b'A'
    compressed = bz2.compress(data)
    for parallelization in (1, 2):
        with tempfile.NamedTemporaryFile(suffix='.bz2', delete=False) as file:
            file.write(compressed)
            fileName = file.name
        try:
            with RapidgzipFile(fileName, parallelization=parallelization) as reader:
                assert reader.read() == data
                index = io.BytesIO()
                reader.export_index(index)
            index.seek(0)
            with RapidgzipFile(fileName, parallelization=parallelization) as reader:
                reader.import_index(index)
                reader.seek(0)
                assert reader.read() == data
        finally:
            os.remove(fileName)


def testPythonInterface(openIndexedFileFromName, compressionLevel, encoder, closeUnderlyingFile=None):
    contents = b"Hello\nWorld!\n"
    rawFile, compressedFile = writeCompressedFile(contents, compressionLevel=compressionLevel, encoder=encoder)
    file = openIndexedFileFromName(compressedFile.name)

    # Based on the Python spec, peek might return more or less bytes than requested
    # but I think in this case it definitely should not return less!
    if hasattr(file, 'peek'):
        assert file.peek(1)[0] == contents[0]
        assert file.peek(1)[0] == contents[0], "The previous peek should not change the internal position"

    assert file.tell() == 0
    assert file.read(2) == contents[:2]
    assert file.tell() == 2

    assert file.seek(0) == 0
    assert file.tell() == 0

    assert not file.closed
    assert not file.writable()
    assert file.readable()
    assert file.seekable()

    b = bytearray(5)
    file.readinto(b)
    assert b == contents[: len(b)]

    # len(array) is the number of elements, not bytes. The buffer protocol guarantees that
    # Py_buffer.len is the byte length: https://docs.python.org/3/c-api/buffer.html#c.Py_buffer.len
    array_buffer = array.array('I', [0] * 4)
    assert file.seek(0) == 0
    n = file.readinto(array_buffer)
    assert n == min(len(array_buffer) * array_buffer.itemsize, len(contents))
    assert bytes(array_buffer)[:n] == contents[:n]

    # readinto writes bytes, so the buffer must be writable.
    try:
        file.readinto(b"read only")
        assert False, "readinto accepted a read-only buffer"
    except (TypeError, BufferError):
        pass

    assert file.seek(1) == 1
    assert file.readline() == b"ello\n"

    assert file.seek(0) == 0
    assert file.readlines() == [x + b'\n' for x in contents.split(b'\n') if x]

    file.close()
    assert file.closed

    # Dirty hack to make os.remove work on Windows as everything must be closed correctly!
    if closeUnderlyingFile:
        closeUnderlyingFile()

    os.remove(compressedFile.name)


def commandExists(name):
    try:
        subprocess.call([name, "-h"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except FileNotFoundError:
        return False

    return True


def openFileAsBytesIO(name):
    with open(name, 'rb') as file:
        return io.BytesIO(file.read())


openedFileForInterfaceTest = None


def openThroughGlobalFile(name, module):
    global openedFileForInterfaceTest
    openedFileForInterfaceTest = open(name, 'rb')
    return module.open(openedFileForInterfaceTest, parallelization=parallelization)


import rapidgzip
from rapidgzip import RapidgzipFile

try:
    import indexed_bzip2
    from indexed_bzip2 import IndexedBzip2File
except ImportError:
    # The rapidgzip repository does not install the standalone indexed_bzip2 extension. The rapidgzip
    # module exposes the same bzip2 classes, so use them when explicitly requested. Requiring the
    # environment variable keeps the librapidarchive tests strict about the standalone package.
    if os.environ.get('RAPIDGZIP_TEST_USE_RAPIDGZIP_BZIP2') != '1':
        raise
    indexed_bzip2 = rapidgzip
    IndexedBzip2File = rapidgzip.IndexedBzip2File


class FileWrapper:
    def __init__(self, fd):
        self.fd = fd

    def seek(self, offset, whence=0) -> int:
        return self.fd.seek(offset, whence)

    def read(self, amt=-1) -> bytes:
        return self.fd.read(amt)

    def tell(self) -> int:
        return self.fd.tell()

    def seekable(self):
        return self.fd.seekable()

    def readable(self):
        return self.fd.readable()

    def writable(self):
        return self.fd.writable()

    def write(self, data):
        raise NotImplemented()

    def close(self):
        self.fd.close()


class NonSeekableFile:
    """File-like object without fileno or seeking, as used by SinglePassFileReader."""

    def __init__(self, data):
        self.buffer = io.BytesIO(data)

    def read(self, size=-1):
        return self.buffer.read(size)

    def write(self, data):
        raise NotImplementedError

    def tell(self):
        return self.buffer.tell()

    def seek(self, offset, whence=io.SEEK_SET):
        raise io.UnsupportedOperation

    def seekable(self):
        return False

    def close(self):
        self.buffer.close()


def testNonSeekableFileObjectWithoutFileno():
    contents = b"Hello\nWorld!\n"
    compressed = gzip.compress(contents)
    file = NonSeekableFile(compressed)
    with rapidgzip.RapidgzipFile(file, io_read_method=rapidgzip.IOReadMethod.SEQUENTIAL) as reader:
        assert reader.read() == contents


def testNoReferenceLeak():
    data = io.BytesIO(gzip.compress(b'x' * 1000))
    baseline = sys.getrefcount(data)
    for _ in range(5):
        file = rapidgzip.RapidgzipFile(data)
        file.read(10)
        file.close()
        del file
    assert sys.getrefcount(data) == baseline


class RaisingReadFile:
    def __init__(self, data):
        self.buffer = io.BytesIO(data)

    def read(self, size=-1):
        raise ValueError("boom")

    def write(self, data):
        raise NotImplementedError

    def tell(self):
        return self.buffer.tell()

    def seek(self, offset, whence=io.SEEK_SET):
        return self.buffer.seek(offset, whence)

    def seekable(self):
        return True

    def close(self):
        self.buffer.close()


def testPythonExceptionIsPreserved():
    file = RaisingReadFile(gzip.compress(b'x' * 1000))
    try:
        rapidgzip.RapidgzipFile(file).read(1)
    except ValueError as exception:
        assert "boom" in str(exception), str(exception)
    else:
        assert False, "The Python exception from read() was not propagated"


class MissingWriteFile:
    """File-like object with all methods PythonFileReader acquires except write()."""

    def __init__(self, data):
        self.buffer = io.BytesIO(data)

    def read(self, size=-1):
        return self.buffer.read(size)

    def tell(self):
        return self.buffer.tell()

    def seek(self, offset, whence=io.SEEK_SET):
        return self.buffer.seek(offset, whence)

    def seekable(self):
        return True

    def close(self):
        self.buffer.close()


def testFailedPythonFileConstruction():
    file = MissingWriteFile(gzip.compress(b'x' * 1000))
    baseline = sys.getrefcount(file)
    for _ in range(5):
        try:
            rapidgzip.RapidgzipFile(file)
        except ValueError:
            pass
        else:
            assert False, "A file object without write() must be rejected"
    assert sys.getrefcount(file) == baseline, "Failed construction leaked references"


def closeReaderAfterUnderlyingFileIsClosed():
    data = io.BytesIO(gzip.compress(b'x' * 1000))
    reader = rapidgzip.RapidgzipFile(data, parallelization=1)
    reader.read(1)
    data.close()
    reader.close()


def testCloseAfterUnderlyingFileIsClosed():
    # close() runs from destructors, so it must not let an exception escape (currently this aborts).
    task = multiprocessing.Process(target=closeReaderAfterUnderlyingFileIsClosed)
    task.start()
    task.join(10)
    if task.is_alive():
        task.terminate()
        task.join()
        raise AssertionError("Closing a reader after its Python file was closed hangs")
    assert task.exitcode == 0, f"Closing a reader after its Python file was closed exited with {task.exitcode}"


class SlowReadFile:
    """File-like object that keeps an asynchronous block finder busy while join_threads() is called."""

    def __init__(self, data):
        self.buffer = io.BytesIO(data)

    def read(self, size=-1):
        time.sleep(0.01)
        return self.buffer.read(size)

    def write(self, data):
        raise NotImplementedError

    def tell(self):
        return self.buffer.tell()

    def seek(self, offset, whence=io.SEEK_SET):
        return self.buffer.seek(offset, whence)

    def seekable(self):
        return True

    def close(self):
        self.buffer.close()


def joinThreadsAfterPartialRead():
    data = bz2.compress(os.urandom(4 * 1024 * 1024), compresslevel=1)
    reader = indexed_bzip2.open(SlowReadFile(data), parallelization=4)
    try:
        reader.read(1)
        reader.join_threads()
    finally:
        reader.close()


def testJoinThreadsDoesNotDeadlock():
    # join_threads() joins the block finder, whose worker reacquires the GIL after reading a Python file.
    task = multiprocessing.Process(target=joinThreadsAfterPartialRead)
    task.start()
    task.join(30)
    if task.is_alive():
        task.terminate()
        task.join()
        raise AssertionError("join_threads() deadlocked while the block finder was reading a Python file")
    assert task.exitcode == 0, f"join_threads() test exited with {task.exitcode}"


def testIndexedBzip2BytesPath():
    contents = b'bytes path test\n' * 1000
    with tempfile.NamedTemporaryFile(suffix='.bz2', delete=False) as file:
        file.write(bz2.compress(contents))
        path = file.name
    try:
        encodedPath = os.fsencode(path)
        with indexed_bzip2.IndexedBzip2File(encodedPath, parallelization=1) as file:
            assert file.read() == contents
        with indexed_bzip2.IndexedBzip2File(encodedPath, parallelization=2) as file:
            assert file.read() == contents
    finally:
        os.remove(path)


class PathLikeOnly:
    """Path-like object with only __fspath__, as supported by the os.PathLike protocol."""

    def __init__(self, path):
        self.path = path

    def __fspath__(self):
        return self.path


def testPathLikeOnlyObjects():
    contents = b'path-like test\n' * 1000
    compressedFiles = [
        ('test.gz', gzip.compress(contents), lambda path: RapidgzipFile(path, parallelization=1)),
        ('test.bz2', bz2.compress(contents), lambda path: IndexedBzip2File(path, parallelization=1)),
        ('test-parallel.bz2', bz2.compress(contents), lambda path: IndexedBzip2File(path, parallelization=2)),
    ]
    with tempfile.TemporaryDirectory() as temporaryDirectory:
        for fileName, compressed, openReader in compressedFiles:
            path = os.path.join(temporaryDirectory, fileName)
            with open(path, 'wb') as file:
                file.write(compressed)

            for pathObject in (PathLikeOnly(path), PathLikeOnly(os.fsencode(path))):
                with openReader(pathObject) as reader:
                    assert reader.read() == contents


def testNonUtf8StringPath():
    # Windows uses UTF-16 paths and cannot represent arbitrary byte names. Even building a bytes path with
    # ntpath.join() decodes its components, so skip before constructing it.
    if sys.platform == 'win32':
        return

    # File systems may reject arbitrary byte names. Skip the test rather than failing on such a platform.
    contents = b'non-UTF-8 path test\n' * 1000
    with tempfile.TemporaryDirectory() as temporaryDirectory:
        for extension, compressed, openReader in [
            ('.gz', gzip.compress(contents), lambda path: RapidgzipFile(path, parallelization=1)),
            ('.bz2', bz2.compress(contents), lambda path: IndexedBzip2File(path, parallelization=1)),
        ]:
            encodedPath = os.path.join(os.fsencode(temporaryDirectory), b'non-utf8-\xff' + extension.encode())
            try:
                with open(encodedPath, 'wb') as file:
                    file.write(compressed)
            except (OSError, UnicodeError):
                # Windows cannot represent arbitrary byte paths and raises UnicodeDecodeError instead of OSError.
                return

            path = os.fsdecode(encodedPath)
            assert os.fsencode(path) == encodedPath
            with openReader(path) as reader:
                assert reader.read() == contents


def testUnicodeStringPath():
    contents = b'unicode path test\n' * 1000
    with tempfile.TemporaryDirectory() as temporaryDirectory:
        unicodeDirectory = os.path.join(temporaryDirectory, 'unicode-\u00e4-\u76ee\u5f55')
        os.makedirs(unicodeDirectory, exist_ok=True)
        compressedFiles = [
            ('test-\u00e4.gz', gzip.compress(contents), lambda path: RapidgzipFile(path, parallelization=1)),
            ('test-\u00e4.bz2', bz2.compress(contents), lambda path: IndexedBzip2File(path, parallelization=1)),
            (
                'test-\u00e4-parallel.bz2',
                bz2.compress(contents),
                lambda path: IndexedBzip2File(path, parallelization=2),
            ),
        ]
        for fileName, compressed, openReader in compressedFiles:
            path = os.path.join(unicodeDirectory, fileName)
            with open(path, 'wb') as file:
                file.write(compressed)
            for pathArgument in (path, Path(path), PathLikeOnly(path)):
                with openReader(pathArgument) as reader:
                    assert reader.read() == contents


def testCliNonUtf8Arg():
    if sys.platform == 'win32':
        return

    contents = b'non-UTF-8 CLI path test\n' * 1000
    with tempfile.TemporaryDirectory() as temporaryDirectory:
        encodedGzipPath = os.path.join(os.fsencode(temporaryDirectory), b'non-utf8-cli-\xff.gz')
        encodedBzip2Path = os.path.join(os.fsencode(temporaryDirectory), b'non-utf8-cli-\xff.bz2')
        try:
            with open(encodedGzipPath, 'wb') as file:
                file.write(gzip.compress(contents))
            with open(encodedBzip2Path, 'wb') as file:
                file.write(bz2.compress(contents))
        except (OSError, UnicodeError):
            return

        gzipPath = os.fsdecode(encodedGzipPath)
        bzip2Path = os.fsdecode(encodedBzip2Path)
        cases = [
            (rapidgzip.cli, gzipPath),
            (rapidgzip.ibzip2_cli, bzip2Path),
        ]
        if indexed_bzip2 is not rapidgzip and hasattr(indexed_bzip2, 'cli'):
            cases.append((indexed_bzip2.cli, bzip2Path))

        oldArgv = sys.argv
        try:
            for index, (cliFunction, compressedPath) in enumerate(cases):
                outputPath = os.path.join(temporaryDirectory, f'cli-output-{index}')
                sys.argv = ['rapidgzip', '-d', '-f', '-q', '-o', outputPath, compressedPath]
                cliFunction()
                with open(outputPath, 'rb') as file:
                    assert file.read() == contents
        finally:
            sys.argv = oldArgv


def testEmbeddedNullInPathIsRejected():
    contents = b'embedded null test\n' * 1000
    with tempfile.TemporaryDirectory() as temporaryDirectory:
        for extension, compressed, openReader in [
            ('.gz', gzip.compress(contents), lambda path: RapidgzipFile(path, parallelization=1)),
            ('.bz2', bz2.compress(contents), lambda path: IndexedBzip2File(path, parallelization=1)),
        ]:
            path = os.path.join(temporaryDirectory, 'valid' + extension)
            with open(path, 'wb') as file:
                file.write(compressed)

            for badPath in (path + '\0ignored' + extension, os.fsencode(path) + b'\0ignored'):
                try:
                    reader = openReader(badPath)
                except ValueError:
                    pass
                else:
                    reader.close()
                    raise AssertionError(f"Embedded null byte in {badPath!r} was accepted")


def testZlibCannotBeDisabled():
    rapidgzipDirectory = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'python', 'rapidgzip')
    environment = dict(os.environ, RAPIDGZIP_BUILD_ZLIB='disable')
    result = subprocess.run(
        [sys.executable, os.path.join(rapidgzipDirectory, 'setup.py'), '--help'],
        cwd=rapidgzipDirectory,
        env=environment,
        capture_output=True,
        text=True,
        timeout=120,
    )
    assert result.returncode != 0, result.stdout + result.stderr
    assert 'RAPIDGZIP_BUILD_ZLIB' in result.stderr, result.stderr


class OversizedReadFile:
    """File-like object violating the read(size) contract by returning more data than requested."""

    def __init__(self, data, oversizedReadSize=4 * 1024 * 1024):
        self.data = data
        self.oversizedReadSize = oversizedReadSize
        self.position = 0

    def seekable(self):
        return True

    def readable(self):
        return True

    def writable(self):
        return False

    def tell(self):
        return self.position

    def seek(self, offset, whence=io.SEEK_SET):
        if whence == io.SEEK_SET:
            self.position = offset
        elif whence == io.SEEK_CUR:
            self.position += offset
        else:
            self.position = len(self.data) + offset
        return self.position

    def read(self, size=-1):
        # Deliberately ignore size. The C++ reader must not overflow its buffer because of this.
        count = self.oversizedReadSize if size >= 0 else len(self.data) - self.position
        start = self.position
        self.position = min(len(self.data), start + count)
        return self.data[start : self.position]

    def write(self, data):
        raise NotImplementedError

    def close(self):
        pass


def testReadReturnsMoreThanRequested():
    compressed = gzip.compress(b"test data" * 1024)
    reader = RapidgzipFile(OversizedReadFile(compressed), parallelization=1)
    try:
        reader.read(1024)
    except Exception as exception:
        print("Correctly rejected a read returning more data than requested:", exception)
    else:
        raise AssertionError("A file object returning more data than requested must be rejected")
    finally:
        reader.close()


def triggerDeadlock(filePath):
    print("Open test file...")
    with open(filePath, 'rb') as fp:
        wrapper = FileWrapper(fp)  # deadlock only seems to happen with a Python wrapper
        with RapidgzipFile(wrapper, verbose=True, parallelization=4) as fd:
            for i in range(100):
                fd.seek(0)
                fd.seek(1000)


def testTriggerDeadlock(filePath):
    for i in range(20):
        triggerDeadlock(filePath)


def testDeadlock(encoder):
    print("Create test file...")
    # We need at least something larger than the chunk size.
    rawFile, compressedFile = createRandomCompressedFile(100 * 1024 * 1024, 6, encoder)

    task = multiprocessing.Process(target=testTriggerDeadlock, args=(compressedFile.name,))
    task.start()
    print("Started test process")
    task.join(10)
    if task.is_alive():
        task.terminate()
        task.join()
        sys.exit(1)


def readAndPrintFirstBytes(file):
    print(file.read(8))


def testRpmallocThreadSafety(encoder):
    rawFile, compressedFile = createRandomCompressedFile(1024 * 1024, 6, encoder)
    with rapidgzip.open(compressedFile.name) as gzipReader:
        thread = threading.Thread(target=readAndPrintFirstBytes, args=[gzipReader])
        thread.start()
        thread.join()


def testMemoryReleaseAfterClose():
    """
    Closing a reader must return the memory of decoded chunks to the OS. Allocator caches otherwise make a
    long-running process appear to retain the peak memory usage of a large decompression.
    """
    if not sys.platform.startswith('linux'):
        return

    import ctypes

    def currentRss():
        with open('/proc/self/statm') as file:
            return int(file.read().split()[1]) * os.sysconf('SC_PAGE_SIZE')

    originalData = bytes(256 * 1024 * 1024)
    compressedData = gzip.compress(originalData, compresslevel=1)
    del originalData
    # Release allocator caches left over from generating the fixture so that the baseline is meaningful.
    try:
        ctypes.CDLL('libc.so.6').malloc_trim(0)
    except (OSError, AttributeError):
        pass
    gc.collect()
    baseline = currentRss()

    gzipFile = rapidgzip.RapidgzipFile(io.BytesIO(compressedData), chunk_size=16 * 1024 * 1024, parallelization=4)
    gzipFile.export_index(io.BytesIO())
    gzipFile.close()
    del gzipFile
    gc.collect()

    hasRpmalloc = hasattr(ctypes.CDLL(rapidgzip.__file__), 'rpmalloc_finalize')
    print(f"rpmalloc compiled into rapidgzip: {hasRpmalloc}")
    print(f"Base memory usage: {baseline / 1e6:.1f} MB")
    print(f"Current memory usage: {currentRss() / 1e6:.1f} MB")
    retained = currentRss() - baseline
    assert retained < 64 * 1024 * 1024, f"Closed reader retained {retained / 1e6:.1f} MB"


def getFileTypeFromReader(format):
    rawFile, gzipFile = createRandomCompressedFile(1024, 6, format if format == 'uncompressed' else 'py' + format)
    with RapidgzipFile(gzipFile.name) as decompressedGzipFile:
        try:
            print("File Type:", decompressedGzipFile.file_type())
            return decompressedGzipFile.file_type()
        except ValueError as exception:
            pass
    return 'None'


def getFileType(format):
    rawFile, gzipFile = createRandomCompressedFile(1024, 6, format if format == 'uncompressed' else 'py' + format)
    print("File Type:", rapidgzip.determineFileType(gzipFile.name))
    return rapidgzip.determineFileType(gzipFile.name)


def testFileTypeAPI():
    assert getFileTypeFromReader('gzip') == 'GZIP'
    assert getFileTypeFromReader('zlib') == 'ZLIB'
    assert getFileTypeFromReader('deflate') == 'DEFLATE'
    # Testing for deflate is unreliable in a fast manner because random data might begin with the bit code for
    # a fixed Huffman block, which does not have anything further redundancies for fast validation without
    # decompression.
    assert getFileTypeFromReader('uncompressed') in ['None', 'DEFLATE']

    assert getFileType('gzip') == 'GZIP'
    assert getFileType('zlib') == 'ZLIB'
    assert getFileType('deflate') == 'DEFLATE'
    assert getFileType('uncompressed') in ['None', 'DEFLATE']


def testDetermineFileTypeKeepsFileDescriptor():
    _, gzipFile = createRandomCompressedFile(1024, 6, 'pygzip')
    fileDescriptor = os.open(gzipFile.name, os.O_RDONLY)
    try:
        assert rapidgzip.determineFileType(fileDescriptor) == 'GZIP'
        # The descriptor must still be usable after determineFileType returned.
        os.fstat(fileDescriptor)
    finally:
        os.close(fileDescriptor)


def testUnclosedFileAtInterpreterShutdown():
    code = (
        "import gzip, io, rapidgzip; "
        "f = rapidgzip.RapidgzipFile(io.BytesIO(gzip.compress(b'x' * 1000))); "
        "assert len(f.read(10)) == 10"
    )
    result = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr


def testNegativeParallelizationIsRejected():
    with tempfile.NamedTemporaryFile(suffix='.bz2') as file:
        file.write(bz2.compress(b'x' * 1000, compresslevel=1))
        file.flush()
        for parallelization in (-1, -2):
            try:
                reader = IndexedBzip2File(file.name, parallelization=parallelization)
            except ValueError:
                pass
            else:
                reader.close()
                raise AssertionError(
                    f"Negative parallelization {parallelization} was accepted instead of raising ValueError"
                )

        try:
            reader = IndexedBzip2File(file.name, parallelization=None)
        except TypeError as exception:
            assert 'must be an integer' in str(exception), exception
        else:
            reader.close()
            raise AssertionError("A non-int parallelization was accepted instead of raising TypeError")

        try:
            reader = rapidgzip.IndexedBzip2File(file.name, parallelization=-1)
        except ValueError:
            pass
        else:
            reader.close()
            raise AssertionError("rapidgzip.IndexedBzip2File accepted a negative parallelization")


def testConversionFailureDoesNotLeak():
    class RaisingIndex:
        def __index__(self):
            raise ValueError("bad index")

    bad = RaisingIndex()

    class FileWithRaisingTell(io.BytesIO):
        def tell(self):
            return bad

    before = sys.getrefcount(bad)
    for _ in range(20):
        try:
            RapidgzipFile(FileWithRaisingTell(b'data'))
        except (TypeError, ValueError):
            pass
    after = sys.getrefcount(bad)
    assert after == before, f"A failed conversion leaked a reference: {before} -> {after}"


class NoneTellFile(io.BytesIO):
    def tell(self):
        return None


def testInvalidFileObjectConversions():
    compressed = bz2.compress(b'x' * 1000, compresslevel=1)
    for readerFactory in (lambda file: RapidgzipFile(file), lambda file: IndexedBzip2File(file)):
        try:
            reader = readerFactory(NoneTellFile(compressed))
        except (TypeError, ValueError) as exception:
            assert 'convert' in str(exception) or 'integer' in str(exception), exception
        else:
            reader.close()
            raise AssertionError("A file object whose tell() returns None was accepted without an exception")


def testIndexImportExport():
    """Exercise bzip2 index export/import for the serial and parallel readers and all index file kinds."""
    data = bytes(range(256)) * 10000
    compressed = bz2.compress(data, compresslevel=1)
    with tempfile.NamedTemporaryFile(suffix='.bz2', delete=False) as file:
        file.write(compressed)
        compressedPath = file.name
    indexPath = compressedPath + '.index'

    try:
        for parallelization in [1, 2]:
            with IndexedBzip2File(compressedPath, parallelization=parallelization) as file:
                expected = file.read()
                assert expected == data
                file.export_index(indexPath)
                assert os.path.getsize(indexPath) > 0

            indexBytes = Path(indexPath).read_bytes()
            assert b',' in indexBytes

            for indexFile in [indexPath, Path(indexPath), io.BytesIO(indexBytes)]:
                with IndexedBzip2File(compressedPath, parallelization=parallelization) as file:
                    file.import_index(indexFile)
                    assert file.read() == expected

            buffer = io.BytesIO()
            with IndexedBzip2File(compressedPath, parallelization=parallelization) as file:
                file.read()
                file.export_index(buffer)
            assert buffer.getvalue() == indexBytes
    finally:
        for path in (compressedPath, indexPath):
            if os.path.exists(path):
                os.remove(path)


if __name__ == '__main__':
    print("indexed_bzip2 version:", indexed_bzip2.__version__)
    print("rapidgzip version:", rapidgzip.__version__)
    print("Cores:", os.cpu_count())

    testFileTypeAPI()
    testBzip2IndexImportSeekToStart()
    testDetermineFileTypeKeepsFileDescriptor()
    testNegativeParallelizationIsRejected()
    testInvalidFileObjectConversions()
    testConversionFailureDoesNotLeak()
    testNonSeekableFileObjectWithoutFileno()
    testNoReferenceLeak()
    testPythonExceptionIsPreserved()
    testFailedPythonFileConstruction()
    testCloseAfterUnderlyingFileIsClosed()
    testJoinThreadsDoesNotDeadlock()
    testIndexedBzip2BytesPath()
    testPathLikeOnlyObjects()
    testNonUtf8StringPath()
    testUnicodeStringPath()
    testCliNonUtf8Arg()
    testEmbeddedNullInPathIsRejected()
    testZlibCannotBeDisabled()
    testUnclosedFileAtInterpreterShutdown()
    testReadReturnsMoreThanRequested()
    testIndexImportExport()
    testDeadlock('pygzip')
    testRpmallocThreadSafety('pygzip')
    testMemoryReleaseAfterClose()

    def test(openIndexedFileFromName, closeUnderlyingFile=None):
        testPythonInterface(
            openIndexedFileFromName, compressionLevel=9, encoder="pybz2", closeUnderlyingFile=closeUnderlyingFile
        )

    for parallelization in [1, 2, 3, 8]:
        print("Test Python Interface of IndexedBzip2File for parallelization = ", parallelization)

        print("  Test opening with IndexedBzip2File")
        test(lambda name: IndexedBzip2File(name, parallelization=parallelization))

        print("  Test opening with IndexedBzip2File and a path-like object")
        test(lambda name: IndexedBzip2File(Path(name), parallelization=parallelization))

        print("  Test opening with indexed_bzip2.open")
        test(lambda name: indexed_bzip2.open(name, parallelization=parallelization))

        print("  Test opening with indexed_bzip2.open and file object with fileno")
        test(lambda name: openThroughGlobalFile(name, indexed_bzip2), lambda: openedFileForInterfaceTest.close())

        print("  Test opening with indexed_bzip2.open and file object without fileno")
        test(lambda name: indexed_bzip2.open(openFileAsBytesIO(name), parallelization=parallelization))

    def test(openIndexedFileFromName, encoder, closeUnderlyingFile=None):
        testPythonInterface(
            openIndexedFileFromName, compressionLevel=9, encoder="pygzip", closeUnderlyingFile=closeUnderlyingFile
        )

    for encoder in ['pygzip', 'pybz2']:
        for parallelization in [1, 2, 3, 8]:
            print("Test Python Interface of RapidgzipFile for parallelization = ", parallelization)

            print("  Test opening with RapidgzipFile")
            test(lambda name: RapidgzipFile(name, parallelization=parallelization), encoder)

            print("  Test opening with rapidgzip.open")
            test(lambda name: rapidgzip.open(name, parallelization=parallelization), encoder)

            print("  Test opening with rapidgzip.open and file object with fileno")
            test(
                lambda name: openThroughGlobalFile(name, rapidgzip), encoder, lambda: openedFileForInterfaceTest.close()
            )

            print("  Test opening with rapidgzip.open and file object without fileno")
            test(lambda name: rapidgzip.open(openFileAsBytesIO(name), parallelization=parallelization), encoder)

    # Regression test for rapidgzip/issues/55
    for size in [512 * 1024 + 2, 1, 2, 4, 128, 1000, 1024, 128 * 1024, 100_000, 200_000, 400_000, 1024 * 1024]:
        original_data = b'A' * size
        compressed_data = bz2.compress(original_data, compresslevel=1)
        compressed_file = io.BytesIO(compressed_data)

        with bz2.BZ2File(compressed_file) as file:
            assert file.read() == b'A' * size

        for openFile in [
            lambda x: rapidgzip.IndexedBzip2File(x, parallelization=1),
            lambda x: rapidgzip.IndexedBzip2File(x, parallelization=2),
            rapidgzip.open,
            lambda x: rapidgzip.RapidgzipFile(x, parallelization=1),
            lambda x: rapidgzip.RapidgzipFile(x, parallelization=2),
        ]:
            with openFile(compressed_file) as file:
                try:
                    decompressed = file.read()
                    assert len(decompressed) == size
                    assert decompressed == original_data
                except Exception:
                    fname = f"broken-{size}-AAAs.bz2"
                    Path(fname).write_bytes(compressed_data)
                    print("Wrote broken file to:", fname)
                    raise

    encoders = ['pybz2']
    if commandExists('bzip2'):
        encoders += ['bzip2']
    if commandExists('pbzip2'):
        encoders += ['pbzip2']

    bufferSizes = [-1, 128, 333, 500, 1024, 1024 * 1024, 64 * 1024 * 1024]
    parameters = [
        TestParameters(size, encoder, compressionLevel, pattern, patternSize, bufferSizes, 1, 'bz2', FileOpener)
        for FileOpener in [RapidgzipFile, IndexedBzip2File]
        for size in [1, 2, 3, 4, 5, 10, 20, 30, 100, 1000, 10000, 100000, 200000, 0]
        for encoder in encoders
        for compressionLevel in range(1, 9 + 1)
        for pattern in ['random', 'sequences']
        for patternSize in ([None] if pattern == 'random' else [1, 2, 8, 123, 257, 2048, 100000])
    ]

    encoders = ['pygzip']
    parameters += [
        TestParameters(size, encoder, compressionLevel, pattern, patternSize, bufferSizes, 1, 'gz', RapidgzipFile)
        for size in [1, 2, 3, 4, 5, 10, 20, 30, 100, 1000, 10000, 100000, 200000, 0]
        for encoder in encoders
        for compressionLevel in range(1, 9 + 1)
        for pattern in ['random', 'sequences']
        for patternSize in ([None] if pattern == 'random' else [1, 2, 8, 123, 257, 2048, 100000])
    ]

    for parallelization in [1, 2, 3, 8]:
        print(f"Will test { parallelization }-parallelization with { len( parameters ) } different bzip2 files")
        parameters = [x._replace(parallelization=parallelization) for x in parameters]

        # The files are too small so that dividing by parallelization is not necessary to avoid oversubscribing
        # the CPU. Even with cpu_count() // 2, the total CPU usage does not exceed 60%
        # max_workers = max(1, (os.cpu_count() - 2) // parallelization)
        #   python3        real 1m11.116s, user  9m11.438s, sys 0m41.820s
        #   python3 -X dev real 9m42.763s, user 51m30.527s, sys 33m37.464s
        # max_workers = 1
        #   python3        real  3m36.056s, user  3m15.755s, sys 0m19.152s
        #   python3 -X dev real 19m59.795s, user 11m58.012s, sys 8m1.521s
        # max_workers = 2
        #   python3        real  1m47.980s, user  3m16.397s, sys 0m18.248s
        #   python3 -X dev real 11m58.835s, user 14m37.603s, sys 9m19.235s
        # max_workers = max(1, os.cpu_count() // 4)  # 6
        #   python3        real 0m43.877s, user  3m55.304s, sys  0m20.435s
        #   python3 -X dev real 7m47.180s, user 28m11.068s, sys 18m29.631s
        # max_workers = max(1, os.cpu_count() // 2)  # 12
        #   python3        real 0m44.114s, user 7m45.942s, sys 0m37.996s
        #   python3 -X dev real 8m2.940s, user 61m11.703s, sys 34m51.367s
        max_workers = os.cpu_count() if 'CI' in os.environ else max(1, os.cpu_count() // 4)
        with concurrent.futures.ProcessPoolExecutor(max_workers=max_workers) as executor:
            for input, output in zip(parameters, executor.map(testDecompression, parameters)):
                assert output == True
