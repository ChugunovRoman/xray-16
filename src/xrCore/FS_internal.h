#ifndef FS_internalH
#define FS_internalH
#pragma once

#include "lzhuf.h"
#if defined(XR_PLATFORM_WINDOWS)
#include <io.h>
#endif
#include <fcntl.h>
#if defined(XR_PLATFORM_POSIX)
#include <sys/stat.h>
#endif
#if defined(XR_PLATFORM_WINDOWS)
#include <sys\stat.h>
#include <share.h>
#include <string>
#include "xrCore/Text/Utf8Utils.hpp"

inline std::wstring Utf8ToWidePath(pcstr path) { return XRay::Utf8::ToWide(path); }
#endif

#if defined(XR_PLATFORM_BSD)
#define _sys_errlist sys_errlist
#endif

void* FileDownload(pcstr fn, size_t* pdwSize = nullptr);
void FileCompress(pcstr fn, pcstr sign, void* data, size_t size);
void* FileDecompress(pcstr fn, pcstr sign, size_t* size = nullptr);

class IReader;
// Full file into RAM via _sopen; nullptr if open/read failed (no assert).
XRCORE_API IReader* TryCreateDiskFileReader(pcstr fname);

class CFileWriter final : public IWriter
{
private:
    FILE* hf;

public:
    CFileWriter(const char* name, bool exclusive)
    {
        hf = nullptr;
        R_ASSERT(name && name[0]);
        fName = name;
        VerifyPath(fName.c_str());
        pstr conv_fn = xr_strdup(name);
        if (!conv_fn)
        {
            Msg("! CFileWriter: OOM / strdup failed for path (exclusive=%d)", exclusive ? 1 : 0);
            return;
        }
        convert_path_separators(conv_fn);
#if defined(XR_PLATFORM_WINDOWS)
        const std::wstring wide_fn = Utf8ToWidePath(conv_fn);
        const wchar_t* wide_name = wide_fn.c_str();
        if (exclusive)
        {
            const int handle = _wsopen(wide_name, _O_WRONLY | _O_TRUNC | _O_CREAT | _O_BINARY, SH_DENYWR);
            if (handle != -1)
            {
                hf = _wfdopen(handle, L"wb");
                if (!hf)
                {
                    _close(handle);
                    string1024 error;
                    xr_strerror(errno, error, sizeof(error));
                    Msg("! _wfdopen failed after _wsopen: '%s'. Error: '%s'.", conv_fn, error);
                }
            }
            else
            {
                string1024 error;
                xr_strerror(errno, error, sizeof(error));
                Msg("! Can't create file (exclusive): '%s'. Error: '%s'.", conv_fn, error);
            }
        }
        else
        {
            hf = _wfopen(wide_name, L"wb");
            if (hf == 0)
            {
                string1024 error;
                xr_strerror(errno, error, sizeof(error));
                Msg("! Can't write file: '%s'. Error: '%s'.", conv_fn, error);
            }
        }
#else
        if (exclusive)
        {
            // The third argument of open() is the mode of a created file, not a share flag as in _sopen():
            // SH_DENYWR (0) there made files nobody can open again, the next write failed with EACCES.
            constexpr int flags = O_WRONLY | O_TRUNC | O_CREAT;
            constexpr mode_t mode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;
            int handle = ::open(conv_fn, flags, mode);
            if (handle == -1 && errno == EACCES)
            {
                // Repair the empty files without any permissions left by the builds that had this bug.
                struct stat info{};
                if (::stat(conv_fn, &info) == 0 && S_ISREG(info.st_mode) && info.st_size == 0 &&
                    (info.st_mode & 0777) == 0 && ::chmod(conv_fn, mode) == 0)
                    handle = ::open(conv_fn, flags, mode);
                else
                    errno = EACCES;
            }
            if (handle != -1)
            {
                hf = _fdopen(handle, "wb");
                if (!hf)
                {
                    _close(handle);
                    string1024 error;
                    xr_strerror(errno, error, sizeof(error));
                    Msg("! _fdopen failed after open: '%s'. Error: '%s'.", conv_fn, error);
                }
            }
            else
            {
                string1024 error;
                xr_strerror(errno, error, sizeof(error));
                Msg("! Can't create file (exclusive): '%s'. Error: '%s'.", conv_fn, error);
            }
        }
        else
        {
            hf = fopen(conv_fn, "wb");
            if (hf == 0)
            {
                string1024 error;
                xr_strerror(errno, error, sizeof(error));
                Msg("! Can't write file: '%s'. Error: '%s'.", conv_fn, error);
            }
        }
#endif
        xr_free(conv_fn);
    }

    ~CFileWriter() override
    {
        if (0 != hf)
        {
            fclose(hf);
            // release RO attrib
#if defined(XR_PLATFORM_WINDOWS)
            u32 dwAttr = GetFileAttributesW(XRay::Utf8::ToWide(fName.c_str()).c_str());
            if ((dwAttr != u32(-1)) && (dwAttr & FILE_ATTRIBUTE_READONLY))
            {
                dwAttr &= ~FILE_ATTRIBUTE_READONLY;
                SetFileAttributesW(XRay::Utf8::ToWide(fName.c_str()).c_str(), dwAttr);
            }
#endif
        }
    }
    // kernel
    void w(const void* _ptr, size_t count) override
    {
        if ((0 != hf) && (0 != count))
        {
            const size_t mb_sz = 0x1000000; // 2 MB
            u8* ptr = (u8*)_ptr;
            size_t req_size;
            for (req_size = count; req_size > mb_sz; req_size -= mb_sz, ptr += mb_sz)
            {
                size_t W = fwrite(ptr, mb_sz, 1, hf);
                string1024 error;
                xr_strerror(errno, error, sizeof(error));
                R_ASSERT3(W == 1, "Can't write mem block to file. Disk maybe full.", error);
            }
            if (req_size)
            {
                size_t W = fwrite(ptr, req_size, 1, hf);
                string1024 error;
                xr_strerror(errno, error, sizeof(error));
                R_ASSERT3(W == 1, "Can't write mem block to file. Disk maybe full.", error);
            }
        }
    };

    void seek(size_t pos) override
    {
        if (0 != hf)
            fseek(hf, pos, SEEK_SET);
    };
    size_t tell() override { return (0 != hf) ? ftell(hf) : 0; };
    bool valid() override { return (0 != hf); }

    void flush() override
    {
        if (hf)
            fflush(hf);
    };
};

// It automatically frees memory after destruction
class CTempReader final : public IReader
{
public:
    CTempReader(void* _data, size_t _size, size_t _iterpos) : IReader(_data, _size, _iterpos) {}
    ~CTempReader() override;
};
class CPackReader final : public IReader
{
    void* base_address;

public:
    CPackReader(void* _base, void* _data, size_t _size) : IReader(_data, _size), base_address(_base) {}
    ~CPackReader() override;
};
class XRCORE_API CFileReader final : public IReader
{
public:
    CFileReader(pcstr name);
    ~CFileReader() override;
};
class CCompressedReader final : public IReader
{
public:
    CCompressedReader(const char* name, const char* sign);
    ~CCompressedReader() override;
};
class CVirtualFileReader final : public IReader
{
private:
#if defined(XR_PLATFORM_WINDOWS)
    void *hSrcFile, *hSrcMap;
#elif defined(XR_PLATFORM_POSIX)
    int hSrcFile;
#else
#   error Select or add implementation for your platform
#endif

#if defined(XR_PLATFORM_WINDOWS)
    CVirtualFileReader(void* hf, void* hm, char* mapped, size_t sz, pcstr dbgName);
#elif defined(XR_PLATFORM_POSIX)
    CVirtualFileReader(int fd, char* mapped, size_t sz, pcstr dbgName);
#endif

public:
    CVirtualFileReader(pcstr cFileName);
    static CVirtualFileReader* TryOpen(pcstr cFileName);
    ~CVirtualFileReader() override;
};

#endif
