// LocatorAPI.cpp: implementation of the CLocatorAPI class.
//
//////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#pragma hdrstop // huh?

#if defined(XR_PLATFORM_WINDOWS)
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#include <sys/utime.h>
#include "xrCore/Text/Utf8Utils.hpp"
#elif defined(XR_PLATFORM_POSIX)
#include <SDL.h>
#include <glob.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "FS_internal.h"
#include "stream_reader.h"
#include "file_stream_reader.h"
#include "xrCore/Threading/Lock.hpp"
#include "xrCore/Threading/ScopeLock.hpp"
#include "Crypto/trivial_encryptor.h"
#include "xrCore/Platform/HwProfile_impl.h"
#include "xrCore/Profiling/StartupMarks.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrCore/Profiling/SysDiag.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "ContentPatches.h"
#include "ContentMerge/Plan.h" // the rules of the walk shared with gw_merge plan

namespace
{
// Resets the content patch caches on scope exit (declared before the files lock, so it runs after the unlock).
// Only the outermost one of a thread resets: a nested one (unmount_layer from a failed mount_layer) runs while the
// outer scope still holds m_files_lock, and the patch lock is taken before m_files_lock elsewhere (lock order).
thread_local u32 patch_cache_reset_depth = 0;
struct PatchCacheReset
{
    PatchCacheReset() { ++patch_cache_reset_depth; }
    ~PatchCacheReset()
    {
        if (0 == --patch_cache_reset_depth)
            xray::content_patches::Invalidate();
    }
    PatchCacheReset(const PatchCacheReset&) = delete;
    PatchCacheReset& operator=(const PatchCacheReset&) = delete;
};
} // namespace

constexpr size_t VFS_STANDARD_FILE = std::numeric_limits<size_t>::max();

const u32 BIG_FILE_READER_WINDOW_SIZE = 1024 * 1024;

xr_unique_ptr<CLocatorAPI> xr_FS;

namespace
{
// 50z1 (plans/optimization_mt/50z1-startup-markers-fs-index.md): appdata subfolders the startup scan leaves out
// (thousands of files and hundreds of folders: on a USB HDD every folder costs a seek). Who reads them (the journal
// lists every call):
//  shaders_cache_oxr   - FS.exist (Virtual) per shader, then r_open: served by lazy_register
//  cached_dyn_textures - FS.exist (Any), r_open, w_close; dir_delete on a cache reset: served by lazy_scan
//  cdb_cache           - FS.exist (Virtual) per level, then r_open: lazy_register
//  crashreports, captures, cache (plugin shadow copies) - direct OS / std::filesystem calls only
constexpr pcstr LAZY_APPDATA_DIRS[] = { "shaders_cache_oxr", "cached_dyn_textures", "cdb_cache", "crashreports",
    "captures", "cache" };
constexpr size_t LAZY_ROOTS_MAX = std::size(LAZY_APPDATA_DIRS);

// The spelling Register stores names in
void NormalizeIndexName(string_path& dest, pcstr name)
{
    xr_strcpy(dest, sizeof dest, name);
    xr_fs_strlwr(dest);
    restore_path_separators(dest);
}

// An archive in a layer (not mounted from there): the whole extension .db / .xdb, or with one digit (.db0 ... .db9)
// as the archives of the base are named. A data file of an addon - .dbf, .dbx, .db_old - is a plain file
bool LayerArchiveExtension(pcstr ext)
{
    if (!ext)
        return false;
    const auto archive = [ext](pcstr stem) {
        const size_t length = xr_strlen(stem);
        if (0 != strncmp(ext, stem, length))
            return false;
        const char tail = ext[length];
        return tail == 0 || (tail >= '0' && tail <= '9' && ext[length + 1] == 0);
    };
    return archive(".db") || archive(".xdb");
}
} // namespace

// An appdata cache the startup scan left out
struct CLocatorAPI::LazyRoot
{
    string_path path{}; // as the index names it: lower case (Windows), '\' separators, the trailing delimiter
    size_t length{};
    // Enumerated in full (lazy_scan, a rescan): from then on the index knows the folder like any other
    std::atomic<bool> scanned{ false };
};

struct CLocatorAPI::IndexState
{
    // Directories the fsgame.ltx pass of _initialize has enumerated: name -> enumerated with the subfolders.
    // Only while that pass runs (initializing).
    xr_map<xr_string, bool> enumerated;
    bool initializing{};

    LazyRoot lazy[LAZY_ROOTS_MAX];
    size_t lazy_count{}; // set in _initialize before any other thread uses FS, read-only afterwards

    // For the "FS: index ..." line
    u32 dirs_enumerated{};
    u32 dirs_repeated{};
    u32 dirs_lazy{};
};

#ifdef _EDITOR
static constexpr pcstr FSLTX = "fs.ltx"
#else
static constexpr pcstr FSLTX = "fsgame.ltx";
#endif

struct _open_file
{
    union
    {
        IReader* _reader;
        CStreamReader* _stream_reader;
    };
    shared_str _fn;
    u32 _used;
};

template <typename T>
struct eq_pointer;

template <>
struct eq_pointer<IReader>
{
    IReader* _val;
    eq_pointer(IReader* p) : _val(p) {}
    bool operator()(_open_file& itm) const { return _val == itm._reader; }
};

template <>
struct eq_pointer<CStreamReader>
{
    CStreamReader* _val;
    eq_pointer(CStreamReader* p) : _val(p) {}
    bool operator()(_open_file& itm) const { return _val == itm._stream_reader; }
};

struct eq_fname_free
{
    shared_str _val;
    eq_fname_free(shared_str s) : _val(s) {}
    bool operator()(_open_file& itm) const { return _val == itm._fn && itm._reader == nullptr; }
};

struct eq_fname_check
{
    shared_str _val;
    eq_fname_check(shared_str s) : _val(s) {}
    bool operator()(_open_file& itm) const { return _val == itm._fn && itm._reader != nullptr; }
};

XRCORE_API xr_vector<_open_file> g_open_files;

void _check_open_file(const shared_str& _fname)
{
    auto it = std::find_if(g_open_files.begin(), g_open_files.end(), eq_fname_check(_fname));
    if (it != g_open_files.end())
        Log("file opened at least twice", _fname.c_str());
}

_open_file& find_free_item(const shared_str& _fname)
{
    auto it = std::find_if(g_open_files.begin(), g_open_files.end(), eq_fname_free(_fname));
    if (it == g_open_files.end())
    {
        g_open_files.resize(g_open_files.size() + 1);
        _open_file& _of = g_open_files.back();
        _of._fn = _fname;
        _of._used = 0;
        return _of;
    }
    return *it;
}

void setup_reader(CStreamReader* _r, _open_file& _of) { _of._stream_reader = _r; }
void setup_reader(IReader* _r, _open_file& _of) { _of._reader = _r; }
template <typename T>
void _register_open_file(T* _r, pcstr _fname)
{
    Lock _lock;
    _lock.Enter();

    shared_str f = _fname;
    _check_open_file(f);

    _open_file& _of = find_free_item(_fname);
    setup_reader(_r, _of);
    _of._used += 1;

    _lock.Leave();
}

template <typename T>
void _unregister_open_file(T* _r)
{
    Lock _lock;
    _lock.Enter();

    auto it = std::find_if(g_open_files.begin(), g_open_files.end(), eq_pointer<T>(_r));
    VERIFY(it != g_open_files.end());
    _open_file& _of = *it;
    _of._reader = nullptr;
    _lock.Leave();
}

XRCORE_API void _dump_open_files(int mode)
{
    if (mode == 1)
    {
        for (const auto& file : g_open_files)
        {
            Log("----opened files");
            if (file._reader != nullptr)
                Msg("[%d] fname:%s", file._used, file._fn.c_str());
        }
    }
    else
    {
        Log("----un-used");
        for (const auto& file : g_open_files)
        {
            if (file._reader == nullptr)
                Msg("[%d] fname:%s", file._used, file._fn.c_str());
        }
    }
    Log("----total count = ", g_open_files.size());
}

CLocatorAPI::CLocatorAPI() :
#ifdef CONFIG_PROFILE_LOCKS
    m_auth_lock(xr_new<Lock>(MUTEX_PROFILE_ID(CLocatorAPI::m_auth_lock))),
    m_files_lock(xr_new<Lock>(MUTEX_PROFILE_ID(CLocatorAPI::m_files_lock)))
#else
    m_auth_lock(xr_new<Lock>()),
    m_files_lock(xr_new<Lock>())
#endif // CONFIG_PROFILE_LOCKS
{
    m_Flags.zero();
#if defined(XR_PLATFORM_WINDOWS)
    // get page size
    SYSTEM_INFO sys_inf;
    GetSystemInfo(&sys_inf);
    dwAllocGranularity = sys_inf.dwAllocationGranularity;
#elif defined(XR_PLATFORM_APPLE)
    dwAllocGranularity = getpagesize();
#elif defined(XR_PLATFORM_POSIX)
    dwAllocGranularity = sysconf(_SC_PAGE_SIZE);
#else
#   error Select or add implementation for your platform
#endif
    m_iLockRescan = 0;
    dwOpenCounter = 0;
    m_index_state = xr_new<IndexState>();
}

CLocatorAPI::~CLocatorAPI()
{
    VERIFY(0 == m_iLockRescan);
    xr_delete(m_auth_lock);
    xr_delete(m_files_lock);
    xr_delete(m_index_state);
}

const CLocatorAPI::file* CLocatorAPI::RegisterExternal(pcstr name)
{
    struct stat buffer;
    if (stat(name, &buffer) == -1)
        return nullptr;
    return Register(name, size_t(-1), 0, 0, buffer.st_size, buffer.st_size, u32(buffer.st_mtime));
}

const CLocatorAPI::file* CLocatorAPI::Register(
    pcstr name, size_t vfs, u32 crc, u32 ptr, u32 size_real, u32 size_compressed, u32 modif, u16 layer)
{
    ZoneScoped;
    ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md

    // string_path, not string256 (the base): the names of the layers are full UTF-8 paths, an alias root adds
    // "@<id>\" - a longer name would end in the invalid parameter handler of xr_strcpy (layer_walk skips longer ones)
    string_path temp_file_name;
    xr_strcpy(temp_file_name, sizeof temp_file_name, name);
    xr_fs_strlwr(temp_file_name);

    restore_path_separators(temp_file_name);
    //Msg("Register[%d] [%s]",vfs,temp_file_name);

    // Register file
    file desc;
    // desc.name = xr_strlwr(xr_strdup(name));
    desc.name = temp_file_name;
    desc.vfs = vfs;
    desc.crc = crc;
    desc.ptr = ptr;
    desc.size_real = size_real;
    desc.size_compressed = size_compressed;
    desc.modif = modif & ~u32(0x3);
    desc.layer = layer;
    // Msg("registering file %s - %d", name, size_real);
    // if file already exist - update info
    files_it I = m_files.find(desc);
    if (I != m_files.end())
    {
        //. Msg("-- file already scanned [%s]", I->name);
        // 50z1: an archive entry over a loose one. Walking that loose folder again would put the loose one back, so
        // the walks already done must not be skipped any more (Recurse).
        if (m_index_state->initializing && vfs != VFS_STANDARD_FILE && I->vfs == VFS_STANDARD_FILE)
            m_index_state->enumerated.clear();

        desc.name = I->name;

        // 10-location-packs.md: a layer covers the name (a rescan of the base, an archive mounted after the layer,
        // a written file): the new entry goes under it, the layer keeps serving the name
        if (I->layer > layer)
        {
            register_under_layers(*I, desc);
            return &*I;
        }
        if (layer > I->layer) // the layer remembers what it covers: unmount_layer puts it back
            m_layers[layer - 1]->covered.emplace(I->name, *I);

        // sad but true, performance option
        // correct way is to erase and then insert new record:
        const_cast<file&>(*I) = desc;
        return &*I;
    }
    else
    {
        desc.name = xr_strdup(desc.name);
    }

    // otherwise insert file
    auto result = m_files.insert(desc).first;
    if (layer)
        m_layers[layer - 1]->added.insert(result->name);

    // Try to register folder(s)
    string_path temp;
    xr_strcpy(temp, sizeof temp, desc.name);
    string_path path;
    string_path folder;
    while (temp[0])
    {
        _splitpath(temp, path, folder, nullptr, nullptr);
        xr_strcat(path, folder);
        if (file_find_it(path) == m_files.end()) // exist(path) without the lazy lookup of 50z1
        {
            desc.name = xr_strdup(path);
            desc.vfs = VFS_STANDARD_FILE;
            desc.ptr = 0;
            desc.size_real = 0;
            desc.size_compressed = 0;
            desc.modif = u32(-1);
            std::pair<files_it, bool> I2 = m_files.insert(desc);

            cpcstr failureDescription = "Failed to register file in filesystem.\n"
                "First argument is the file we tried to insert, "
                "second is the file that prevented the insertion.";
            R_ASSERT4(I2.second, failureDescription, path, I2.first->name);
            if (layer)
                m_layers[layer - 1]->added.insert(I2.first->name);
        }
        xr_strcpy(temp, sizeof temp, path);
        auto last_char = &temp[xr_strlen(temp) - 1];
        if (xr_strcmp(last_char, "\\") == 0 || xr_strcmp(last_char, "/") == 0)
            temp[xr_strlen(temp) - 1] = 0;
        if (xr_strcmp(last_char, ":") == 0)
            temp[xr_strlen(temp) - 2] = 0;
    }
    return &*result;
}

#if defined(XR_PLATFORM_WINDOWS)
IReader* open_chunk(void* ptr, u32 ID, pcstr archiveName, size_t archiveSize, bool shouldDecrypt = false)
{
    u32 dwType = INVALID_SET_FILE_POINTER;
    size_t dwSize = 0;
    DWORD read_byte;
    u32 pt = SetFilePointer(ptr, 0, nullptr, FILE_BEGIN);
    VERIFY(pt != INVALID_SET_FILE_POINTER);

    while (true)
    {
        bool res = ReadFile(ptr, &dwType, 4, &read_byte, nullptr);

        if (read_byte == 0)
            return nullptr;
        //. VERIFY(res&&(read_byte==4));

        u32 tempSize = 0;
        res = ReadFile(ptr, &tempSize, 4, &read_byte, nullptr);
        dwSize = tempSize;

        if (read_byte == 0)
            return nullptr;
        //. VERIFY(res&&(read_byte==4));

        if ((dwType & ~CFS_CompressMark) == ID)
        {
            u8* src_data = xr_alloc<u8>(dwSize);
            res = ReadFile(ptr, src_data, dwSize, &read_byte, nullptr);

            VERIFY(res && (read_byte == dwSize));
            if (dwType & CFS_CompressMark)
            {
                u8* dest = nullptr;
                size_t dest_sz = 0;

                if (shouldDecrypt) // Try WW key first
                    g_trivial_encryptor.decode(src_data, dwSize, src_data);

                bool result = _decompressLZ(&dest, &dest_sz, src_data, dwSize, archiveSize);

                if (!result && shouldDecrypt)
                {
                    // Let's try to decode with RU key
                    g_trivial_encryptor.encode(src_data, dwSize, src_data); // rollback
                    g_trivial_encryptor.decode(src_data, dwSize, src_data, trivial_encryptor::key_flag::russian);
                    result = _decompressLZ(&dest, &dest_sz, src_data, dwSize, archiveSize);
                }
                R_ASSERT3(result, "Can't decompress archive", archiveName);

                xr_free(src_data);
                return xr_new<CTempReader>(dest, dest_sz, 0);
            }
            return xr_new<CTempReader>(src_data, dwSize, 0);
        }

        pt = SetFilePointer(ptr, dwSize, nullptr, FILE_CURRENT);
        if (pt == INVALID_SET_FILE_POINTER)
            return nullptr;
    }
    return nullptr;
};
#elif defined(XR_PLATFORM_POSIX)
IReader* open_chunk(int fd, u32 ID, pcstr archiveName, size_t archiveSize, bool shouldDecrypt = false)
{
    u32 dwType;
    size_t dwSize = 0;
    ssize_t read_byte;
    ::lseek(fd, 0L, SEEK_SET);

    while (true)
    {
        read_byte = _read(fd, &dwType, 4);
        if (read_byte == -1)
            return nullptr;
        else if (read_byte == 0)
            return nullptr;

        u32 tempSize = 0;
        read_byte = _read(fd, &tempSize, 4);
        dwSize = tempSize;
        if (read_byte == -1)
            return nullptr;
        else if (read_byte == 0)
            return nullptr;

        if ((dwType & ~CFS_CompressMark) == ID)
        {
            u8* src_data = xr_alloc<u8>(dwSize);
            read_byte = _read(fd, src_data, dwSize);

            VERIFY(static_cast<size_t>(read_byte) == dwSize);
            if (dwType & CFS_CompressMark)
            {
                u8* dest = nullptr;
                size_t dest_sz = 0;

                if (shouldDecrypt)
                    g_trivial_encryptor.decode(src_data, dwSize, src_data);

                bool result = _decompressLZ(&dest, &dest_sz, src_data, dwSize, archiveSize);

                if (!result && shouldDecrypt)
                {
                    // Let's try to decode with RU key
                    g_trivial_encryptor.decode(src_data, dwSize, src_data, trivial_encryptor::key_flag::russian);
                    result = _decompressLZ(&dest, &dest_sz, src_data, dwSize, archiveSize);
                }
                R_ASSERT3(result, "Can't decompress archive", archiveName);

                xr_free(src_data);
                return xr_new<CTempReader>(dest, dest_sz, 0);
            }
            return xr_new<CTempReader>(src_data, dwSize, 0);
        }

        if(-1 == ::lseek(fd, dwSize, SEEK_CUR))
            return nullptr;
    }
    return nullptr;
};
#else
#   error Select or add implementation for your platform
#endif

void CLocatorAPI::LoadArchive(archive& A, pcstr entrypoint)
{
    ZoneScoped;

    // Create base path
    string_path fs_entry_point;
    bool shouldDecrypt = false;
    fs_entry_point[0] = 0;
    if (A.header)
    {
        shared_str read_path = A.header->r_string("header", "entry_point");
        if (0 == xr_stricmp(read_path.c_str(), "gamedata"))
        {
            read_path = "$fs_root$";
            FS_Path* root = nullptr;
            if (get_path(read_path.c_str(), &root))
            {
                // R_ASSERT3 (root, "path not found ", read_path.c_str());
                xr_strcpy(fs_entry_point, sizeof fs_entry_point, root->m_Path);
            }
            xr_strcat(fs_entry_point, "gamedata" DELIMITER);
        }
        else
        {
            string256 alias_name;
            alias_name[0] = 0;
            R_ASSERT2(*read_path.c_str() == '$', read_path.c_str());

            int count = sscanf(read_path.c_str(), "%[^\\]s", alias_name);
            R_ASSERT2(count == 1, read_path.c_str());

            FS_Path* root = nullptr;
            if (get_path("$fs_root$", &root))
            {
                // R_ASSERT3 (root, "path not found ", alias_name);
                xr_strcpy(fs_entry_point, sizeof fs_entry_point, root->m_Path);
            }
            xr_strcat(fs_entry_point, sizeof fs_entry_point, read_path.c_str() + xr_strlen(alias_name) + 1);
        }
    }
    else
    {
        Msg("~ Found archive without ini header: %s", A.path.c_str());

        if (!strstr(A.path.c_str(), ".xdb"))
        {
            Msg("Assuming that [%s] is encrypted ShoC archive", A.path.c_str());
            shouldDecrypt = true;
        }
        FS_Path* root = nullptr;
        if (get_path("$fs_root$", &root))
        {
            // R_ASSERT3 (root, "path not found ", read_path.c_str());
            xr_strcpy(fs_entry_point, sizeof fs_entry_point, root->m_Path);
        }
        xr_strcat(fs_entry_point, "gamedata" DELIMITER);
    }
    if (entrypoint)
        xr_strcpy(fs_entry_point, sizeof fs_entry_point, entrypoint);

    // Read FileSystem
    A.open();
    IReader* hdr = open_chunk(A.hSrcFile, 1, A.path.c_str(), A.size, shouldDecrypt);

    R_ASSERT(hdr);

    while (!hdr->eof())
    {
        archive_file_header header{ *hdr };

        string_path full;
        strconcat(full, fs_entry_point, header.name);
        Register(full, A.vfs_idx, header.crc, header.ptr, header.size_real, header.size_compr, A.modif);
    }
    hdr->close();
} //-V773

void CLocatorAPI::archive::open()
{
#if defined(XR_PLATFORM_WINDOWS)
    // Open the file
    if (hSrcFile && hSrcMap)
        return;

    hSrcFile = CreateFileW(XRay::Utf8::ToWide(path.c_str()).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    R_ASSERT(hSrcFile != INVALID_HANDLE_VALUE);
    hSrcMap = CreateFileMapping(hSrcFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
    R_ASSERT(hSrcMap != INVALID_HANDLE_VALUE);

    FILETIME ftCreate{}, ftAccess{}, ftWrite{};
    GetFileTime(hSrcFile, &ftCreate, &ftAccess, &ftWrite);
    const ULARGE_INTEGER writeTime{ { ftWrite.dwLowDateTime, ftWrite.dwHighDateTime } };
    // Convert Windows FILETIME (100-ns intervals since 1601) to Unix seconds
    modif = static_cast<u32>((writeTime.QuadPart - 116444736000000000ULL) / 10000000ULL);

    LARGE_INTEGER fileSize{};
    R_ASSERT(GetFileSizeEx(hSrcFile, &fileSize));
    size = static_cast<size_t>(fileSize.QuadPart);
#elif defined(XR_PLATFORM_POSIX)
    struct stat file_info;
    // Open the file
    if (hSrcFile)
        return;

    pstr conv_path = xr_strdup(path.c_str());
    convert_path_separators(conv_path);
    hSrcFile = ::open(conv_path, O_RDONLY, S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
    R_ASSERT(hSrcFile != -1);
    stat(conv_path, &file_info);
#   ifdef XR_PLATFORM_APPLE
    modif = file_info.st_mtimespec.tv_sec;
#   else
    modif = file_info.st_mtim.tv_sec;
#   endif
    xr_free(conv_path);
    size = file_info.st_size;
#else
#   error Select or add implementation for your platform
#endif
    R_ASSERT(size > 0);
}

void CLocatorAPI::archive::close()
{
#if defined(XR_PLATFORM_WINDOWS)
    CloseHandle(hSrcMap);
    hSrcMap = nullptr;
    CloseHandle(hSrcFile);
    hSrcFile = nullptr;
#elif defined(XR_PLATFORM_POSIX)
    ::close(hSrcFile);
    hSrcFile = -1;
#else
#   error Select or add implementation for your platform
#endif
}

void CLocatorAPI::ProcessArchive(pcstr _path)
{
    ZoneScoped;

    // find existing archive
    shared_str path = _path;

    for (const auto& it : m_archives)
        if (it.path == path)
            return;

    m_archives.push_back(archive());
    archive& A = m_archives.back();
    A.vfs_idx = m_archives.size() - 1;
    A.path = path;

    A.open();

    // Read header
    bool bProcessArchiveLoading = true;
    IReader* hdr = open_chunk(A.hSrcFile, CFS_HeaderChunkID, A.path.c_str(), A.size);

    if (hdr)
    {
        A.header = xr_new<CInifile>(hdr, "archive_header");
        hdr->close();
        bProcessArchiveLoading = A.header->r_bool("header", "auto_load");
    }
    if (bProcessArchiveLoading || strstr(Core.Params, "-auto_load_arch"))
        LoadArchive(A);
    else
        A.close();
}

void CLocatorAPI::unload_archive(CLocatorAPI::archive& A)
{
    ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md
    files_it I = m_files.begin();
    for (; I != m_files.end(); ++I)
    {
        const file& entry = *I;
        if (entry.vfs == A.vfs_idx)
        {
#ifndef MASTER_GOLD
            Msg("unregistering file [%s]", I->name);
#endif // #ifndef MASTER_GOLD
            auto str = pstr(I->name);
            xr_free(str);
            m_files.erase(I);
            break;
        }
    }
    A.close();
}

bool ignore_name(const char* _name);

// plans/addons_api_support/10-location-packs.md: desc (a lower layer than top) takes its place in the chain of the
// entries this name has under the layers: right under the lowest layer above it
void CLocatorAPI::register_under_layers(const file& top, const file& desc)
{
    VERIFY(desc.layer < top.layer && top.layer <= m_layers.size());
    fs_layer* L = m_layers[top.layer - 1];
    for (;;)
    {
        const auto covered = L->covered.find(top.name);
        if (covered == L->covered.end())
        {
            // The layer brought the name: from now on it covers the new entry
            L->added.erase(top.name);
            L->covered.emplace(top.name, desc);
            return;
        }
        if (covered->second.layer == desc.layer)
        {
            covered->second = desc;
            return;
        }
        if (covered->second.layer < desc.layer)
        {
            // desc's own layer lies between: it covers what was under L, L covers desc
            fs_layer& own = *m_layers[desc.layer - 1];
            own.added.erase(top.name);
            own.covered[top.name] = covered->second;
            covered->second = desc;
            return;
        }
        L = m_layers[covered->second.layer - 1];
    }
}

// The folder physical_dir under the names virtual_dir (both with the trailing delimiter). False when the folder
// cannot be enumerated.
bool CLocatorAPI::layer_walk(u16 index, pcstr physical_dir, pcstr virtual_dir, u32& files, size_t private_prefix)
{
    struct entry
    {
        xr_string name; // as the disk spells it
        bool folder;
        u32 size;
        u32 time_write;
    };
    xr_vector<entry> entries;

    string_path mask;
    strconcat(sizeof mask, mask, physical_dir, "*");
    convert_path_separators(mask);
#if defined(XR_PLATFORM_WINDOWS)
    _wfinddata64i32_t data{};
    const intptr_t handle = _wfindfirst(XRay::Utf8::ToWide(mask).c_str(), &data);
    if (handle == -1)
        return false;
    do
    {
        if (data.attrib & _A_HIDDEN)
            continue;
        entries.push_back({ XRay::Utf8::FromWide(data.name), (data.attrib & _A_SUBDIR) != 0,
            static_cast<u32>(data.size), static_cast<u32>(data.time_write) });
    } while (_wfindnext(handle, &data) == 0);
    _findclose(handle);
#elif defined(XR_PLATFORM_POSIX)
    glob_t globbuf{};
    const int found = glob(mask, GLOB_NOSORT, nullptr, &globbuf);
    if (found == GLOB_NOMATCH)
        return true; // an empty folder (mount_layer has checked the root is there)
    if (found != 0)
        return false;
    for (size_t i = 0; i < globbuf.gl_pathc; ++i)
    {
        struct stat fi;
        if (0 != stat(globbuf.gl_pathv[i], &fi))
            continue;
        const bool folder = (fi.st_mode & S_IFMT) == S_IFDIR;
        if (!folder && (fi.st_mode & S_IFMT) != S_IFREG)
            continue; // "hidden" for the walk, as in Recurse
        pcstr name = strrchr(globbuf.gl_pathv[i], '/');
        name = name ? name + 1 : globbuf.gl_pathv[i];
#   ifdef XR_PLATFORM_APPLE
        const u32 time_write = (u32)fi.st_mtimespec.tv_sec;
#   else
        const u32 time_write = (u32)fi.st_mtim.tv_sec;
#   endif
        entries.push_back({ name, folder, static_cast<u32>(fi.st_size), time_write });
    }
    globfree(&globbuf);
#else
#   error Select or add implementation for your platform
#endif

    fs_layer& L = *m_layers[index - 1];
    for (const entry& it : entries)
        layer_walk_entry(L, index, physical_dir, virtual_dir, it.name.c_str(), it.folder, it.size, it.time_write,
            private_prefix, files, true);
    return true;
}

// One entry of a walk of a layer under the names virtual_dir (both with the trailing delimiter): registers it - a
// folder, and the walk into it while `on_disk` - or keeps it out by the rules of the walk. `name` is the last component
// of the entry. While `on_disk` (the walk of the disk) the entry goes into fs_layer::walked, so that layer_replay
// registers the same entries under an alias root without enumerating those folders of the disk again.
void CLocatorAPI::layer_walk_entry(fs_layer& L, u16 index, pcstr physical_dir, pcstr virtual_dir, pcstr name,
    bool folder, u32 size, u32 time_write, size_t private_prefix, u32& files, bool on_disk)
{
    if (0 == xr_strcmp(name, ".") || 0 == xr_strcmp(name, "..") || ignore_name(name))
        return;

    // A name that does not fit a path of the index (UTF-8 doubles the bytes of Cyrillic, an alias root adds
    // "@<id>\"): Register and the readers would fail on it - the file is not mounted. The rule of the library
    // (xray::content_merge::WalkNameTooLong: gw_merge plan skips the same names)
    static_assert(sizeof(string_path) == xray::content_merge::kIndexPathBytes, "the index paths of the library");
    if (xray::content_merge::WalkNameTooLong(xr_strlen(physical_dir), xr_strlen(virtual_dir), xr_strlen(name), folder))
    {
        Msg("! FS: layer '%s': name too long (%u bytes and more), skipped [%s%s]", L.id.c_str(),
            u32(sizeof(string_path)), virtual_dir, name);
        return;
    }
    string_path physical, virtual_name;
    strconcat(sizeof physical, physical, physical_dir, name);
    strconcat(sizeof virtual_name, virtual_name, virtual_dir, name);
    xr_fs_strlwr(virtual_name);
    // The path of the entry under the physical root of the layer, as the disk spells it: what the walk records
    pcstr relative = physical + xr_strlen(L.physical_root);
    // A layer without an owner has no alias roots (mount_layer_alias), and an entry outside physical_root belongs to no
    // replay: nothing to record for
    const bool record = on_disk && !L.owner.empty() &&
        0 == strncmp(physical_dir, L.physical_root, xr_strlen(L.physical_root));
    if (folder)
    {
        if (!L.owner.empty() && name[0] == '@')
        {
            // 14-addon-resource-scoping.md: "@<id>\" are the names of the alias roots of the addons
            Msg("! FS: layer '%s': a folder named '@...' is reserved for the addon aliases, skipped [%s]",
                L.id.c_str(), physical);
            return;
        }
        // Recorded before the trailing delimiter goes onto `physical`: `relative` names the folder itself, not
        // "the folder\" (layer_replay splits it back into a folder and a name)
        if (record)
        {
            fs_layer::walked_entry recorded;
            recorded.relative = relative;
            recorded.folder = true;
            L.walked.push_back(std::move(recorded));
        }
        xr_strcat(physical, DELIMITER);
        xr_strcat(virtual_name, DELIMITER);
        Register(virtual_name, VFS_STANDARD_FILE, 0, 0, 0, 0, 0, index); // "insert self" of Recurse
        if (on_disk)
            layer_walk(index, physical, virtual_name, files, private_prefix);
        return;
    }
    if (LayerArchiveExtension(strext(virtual_name)))
    {
        Msg("! FS: layer '%s': archives are not mounted from a layer, skipped [%s]", L.id.c_str(), physical);
        return;
    }
    bool priv = false;
    if (private_prefix && !L.private_masks.empty())
    {
        // 14-addon-resource-scoping.md: a private file of the addon - only under its alias roots
        string_path under_root;
        xr_strcpy(under_root, physical + private_prefix);
        xr_fs_strlwr(under_root);
        if (layer_private(L, under_root))
        {
            L.private_names.emplace_back(under_root);
            priv = true;
        }
    }
    if (record)
    {
        fs_layer::walked_entry recorded;
        recorded.relative = relative;
        recorded.size = size;
        recorded.time_write = time_write;
        recorded.priv = priv;
        L.walked.push_back(std::move(recorded));
    }
    if (priv)
        return; // an alias root serves it (private_prefix 0 there), not the public root of the layer
    Register(virtual_name, VFS_STANDARD_FILE, 0, 0, size, size, time_write, index);
    ++files;
}

// The entries of fs_layer::walked that lie under the alias root `A`, registered under its names as layer_walk would:
// no disk - the walk of the physical root of the layer saw them already (mount_layer_alias). False - there is nothing
// to replay (the root does not lie under physical_root, or the layer was walked without a recording)
bool CLocatorAPI::layer_replay(u16 index, fs_layer& L, const fs_layer::alias_root& A, u32& files)
{
    const size_t root_length = xr_strlen(L.physical_root);
    const size_t alias_length = xr_strlen(A.physical_root);
    if (L.walked.empty() || alias_length <= root_length || 0 != strncmp(A.physical_root, L.physical_root, root_length))
        return false;
    // The entries it takes are the ones under "<name>\" at the start of their relative path; the folder of the root
    // itself is the root, not an entry under it
    pcstr prefix = A.physical_root + root_length;
    const size_t prefix_length = alias_length - root_length;
    for (const fs_layer::walked_entry& it : L.walked)
    {
        if (it.relative.size() <= prefix_length)
            continue;
        // The disk may spell the folder of the root in another case than the caller gives it
        bool under = true;
        for (size_t i = 0; i < prefix_length; ++i)
        {
            const char a = it.relative[i];
            const char b = prefix[i];
            if (a == b || (a >= 'A' && a <= 'Z' && char(a + 32) == b) || (b >= 'A' && b <= 'Z' && char(b + 32) == a))
                continue;
            under = false;
            break;
        }
        if (!under)
            continue;
        pcstr below = it.relative.c_str() + prefix_length;
        pcstr slash = strrchr(below, '\\');
        const pcstr slash_posix = strrchr(below, '/');
        if (!slash || (slash_posix && slash_posix > slash))
            slash = slash_posix;
        const xr_string dir = slash ? xr_string(below, size_t(slash - below) + 1) : xr_string();
        pcstr name = slash ? slash + 1 : below;
        // The name must fit an index path under the alias root, as the walk of the disk checks it: the paths below are
        // built only when they fit (strconcat would clear them and the entry would go under a bare leaf name)
        if (xray::content_merge::WalkNameTooLong(alias_length + dir.size(), A.virtual_root_length + dir.size(),
                xr_strlen(name), it.folder))
        {
            Msg("! FS: layer '%s': name too long (%u bytes and more), skipped [%s%s]", L.id.c_str(),
                u32(sizeof(string_path)), A.virtual_root, name);
            continue;
        }
        string_path physical_dir, virtual_dir;
        strconcat(sizeof physical_dir, physical_dir, A.physical_root, dir.c_str());
        strconcat(sizeof virtual_dir, virtual_dir, A.virtual_root, dir.c_str());
        xr_fs_strlwr(virtual_dir);
        layer_walk_entry(L, index, physical_dir, virtual_dir, name, it.folder, it.size, it.time_write, 0, files, false);
    }
    return true;
}

bool CLocatorAPI::layer_private(const fs_layer& L, pcstr relative_name) const
{
    for (const xr_string& mask : L.private_masks)
    {
        if (PatternMatch(relative_name, mask.c_str()))
            return true;
    }
    return false;
}

namespace
{
template <typename Root>
bool layer_name_under(pcstr name, const Root& root)
{
    return 0 == strncmp(name, root.virtual_root, root.virtual_root_length);
}
} // namespace

// The files the public root of the layer covers now (not the folders, not the names of its alias roots)
u32 CLocatorAPI::layer_covered_files(const fs_layer& L) const
{
    u32 count = 0;
    for (const auto& it : L.covered)
    {
        pcstr name = it.first;
        if (name[xr_strlen(name) - 1] == _DELIMITER)
            continue;
        const bool alias = std::any_of(L.aliases.begin(), L.aliases.end(),
            [name](const fs_layer::alias_root& A) { return layer_name_under(name, A); });
        if (!alias)
            ++count;
    }
    return count;
}

namespace
{
bool layer_folder_exists(pcstr physical_root) // with the trailing delimiter
{
    string_path folder;
    xr_strcpy(folder, physical_root);
    folder[xr_strlen(folder) - 1] = '\0';
    convert_path_separators(folder);
#if defined(XR_PLATFORM_WINDOWS)
    const DWORD attributes = GetFileAttributesW(XRay::Utf8::ToWide(folder).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
#elif defined(XR_PLATFORM_POSIX)
    struct stat fi;
    return 0 == stat(folder, &fi) && (fi.st_mode & S_IFMT) == S_IFDIR;
#else
#   error Select or add implementation for your platform
#endif
}

// 14-addon-resource-scoping.md: the alias root "@<owner>\" must be one folder name: no '@', no separators
bool layer_owner_valid(pcstr owner)
{
    if (!owner[0])
        return false;
    for (pcstr c = owner; *c; ++c)
    {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_'))
            return false;
    }
    return true;
}
} // namespace

u16 CLocatorAPI::mount_layer(
    pcstr id, pcstr physical_root, pcstr virtual_root, bool writable, const layer_options* options)
{
    R_ASSERT(id && id[0] && physical_root && physical_root[0]);
    pcstr owner = options && options->owner && options->owner[0] ? options->owner : nullptr;
    if (owner && !layer_owner_valid(owner))
    {
        Msg("! FS: layer '%s': invalid owner '%s' (allowed: a-z 0-9 _)", id, owner);
        return 0;
    }
    if (find_layer(id))
    {
        Msg("! FS: layer '%s' is mounted already", id);
        return 0;
    }
    if (m_layers.size() >= size_t(u16(-1)))
    {
        Msg("! FS: layer '%s': too many layers", id);
        return 0;
    }
    FS_Path* game_data = nullptr;
    if (!virtual_root && !get_path("$game_data$", &game_data))
    {
        Msg("! FS: layer '%s': no $game_data$ in fsgame.ltx to mount it over", id);
        return 0;
    }

    auto* L = xr_new<fs_layer>();
    L->id = id;
    L->writable = writable;
    if (owner)
        L->owner = owner;
    if (options && options->private_masks)
    {
        for (const xr_string& mask : *options->private_masks)
        {
            string_path normalized;
            xr_strcpy(normalized, mask.c_str());
            restore_path_separators(normalized);
            xr_fs_strlwr(normalized);
            pcstr begin = normalized;
            while (*begin == _DELIMITER)
                ++begin;
            if (*begin)
                L->private_masks.emplace_back(begin);
        }
    }
    xr_strcpy(L->physical_root, physical_root);
    restore_path_separators(L->physical_root);
    if (L->physical_root[xr_strlen(L->physical_root) - 1] != _DELIMITER)
        xr_strcat(L->physical_root, DELIMITER);
    if (writable)
        VerifyPath(L->physical_root); // the writes need the folder; an empty one is a valid layer
    if (!layer_folder_exists(L->physical_root))
    {
        Msg("! FS: layer '%s': no folder [%s]", id, L->physical_root);
        xr_delete(L);
        return 0;
    }
    NormalizeIndexName(L->virtual_root, virtual_root ? virtual_root : game_data->m_Path);
    if (L->virtual_root[xr_strlen(L->virtual_root) - 1] != _DELIMITER)
        xr_strcat(L->virtual_root, DELIMITER);
    L->virtual_root_length = xr_strlen(L->virtual_root);

    CTimer timer;
    timer.Start();
    // The DLTX / XMLOverride patch lookups depend on the layers: dropped after the lock is released (lock order)
    const PatchCacheReset patch_cache_reset;
    ScopeLock files_scope(m_files_lock); // Register locks it again: recursive
    // The record of the walk of the layer below (fs_layer::walked) serves only mount_layer_alias, and an alias root goes
    // only onto the top layer: from here on nobody replays it. Freed, so that the records of all the addons do not stay
    // for the whole session (one entry per file of each of them)
    if (!m_layers.empty())
        xr_vector<fs_layer::walked_entry>().swap(m_layers.back()->walked);
    m_layers.push_back(L);
    const u16 index = u16(m_layers.size());
    const bool walked = layer_walk(index, L->physical_root, L->virtual_root, L->files,
        L->private_masks.empty() ? 0 : xr_strlen(L->physical_root));
    if (!walked)
    {
        Msg("! FS: layer '%s': cannot enumerate [%s]", id, L->physical_root);
        unmount_layer(id);
        return 0;
    }

    const u32 covered_files = layer_covered_files(*L);
    Msg("FS: layer %u '%s'%s mounted over [%s]: %u files from [%s], %u of them cover other files, %f sec", index, id,
        writable ? " (writable)" : "", L->virtual_root, L->files, L->physical_root, covered_files,
        timer.GetElapsed_sec());
    if (!L->private_names.empty())
        Msg("FS: layer '%s': %u private files (only under its alias roots)", id, u32(L->private_names.size()));
    return index;
}

bool CLocatorAPI::mount_layer_alias(pcstr id, pcstr physical_root, pcstr virtual_root)
{
    R_ASSERT(id && id[0] && physical_root && physical_root[0] && virtual_root && virtual_root[0]);
    const u16 index = find_layer(id);
    if (!index || index != m_layers.size())
    {
        Msg("! FS: layer '%s' is %s, no alias root [%s]", id, index ? "not the top one" : "not mounted",
            virtual_root);
        return false;
    }
    fs_layer* L = m_layers.back();
    if (L->writable)
    {
        Msg("! FS: layer '%s' is writable, no alias root [%s]", id, virtual_root);
        return false;
    }

    fs_layer::alias_root A;
    xr_strcpy(A.physical_root, physical_root);
    restore_path_separators(A.physical_root);
    if (A.physical_root[xr_strlen(A.physical_root) - 1] != _DELIMITER)
        xr_strcat(A.physical_root, DELIMITER);
    if (!layer_folder_exists(A.physical_root))
        return true; // the addon has no such folder: nothing to mount
    NormalizeIndexName(A.virtual_root, virtual_root);
    if (A.virtual_root[xr_strlen(A.virtual_root) - 1] != _DELIMITER)
        xr_strcat(A.virtual_root, DELIMITER);
    A.virtual_root_length = xr_strlen(A.virtual_root);
    for (const fs_layer::alias_root& other : L->aliases)
    {
        // physical_name takes the first alias root the name lies under: they must not nest
        const size_t common = std::min(A.virtual_root_length, other.virtual_root_length);
        if (0 == strncmp(A.virtual_root, other.virtual_root, common))
        {
            Msg("! FS: layer '%s': the alias root [%s] overlaps [%s], skipped", id, A.virtual_root, other.virtual_root);
            return false;
        }
    }

    CTimer timer;
    timer.Start();
    // The DLTX / XMLOverride patch lookups depend on the layers: dropped after the lock is released (lock order)
    const PatchCacheReset patch_cache_reset;
    ScopeLock files_scope(m_files_lock); // Register locks it again: recursive
    // Before the walk: physical_name of the entries it registers needs the root
    L->aliases.push_back(A);
    fs_layer::alias_root& root = L->aliases.back();
    // The folders of the alias root were walked already, as a part of physical_root (the walk of it keeps what it found
    // in fs_layer::walked): the entries come from that walk, the disk is enumerated again only when there is nothing to
    // replay - a root outside physical_root, or a layer walked without a recording
    if (!layer_replay(index, *L, root, root.files) &&
        !layer_walk(index, root.physical_root, root.virtual_root, root.files, 0))
        Msg("! FS: layer '%s': cannot enumerate [%s] for the alias root", id, root.physical_root);
    Msg("FS: layer %u '%s': alias root [%s]: %u files from [%s], %f sec", index, id, root.virtual_root, root.files,
        root.physical_root, timer.GetElapsed_sec());
    return true;
}

// A write of virtual_name goes into the top writable layer when a layer serves the name now (the write must stay
// with the layers that changed the file); false - the name is written where it lies
bool CLocatorAPI::writable_layer_name(pcstr virtual_name, string_path& physical) const
{
    ScopeLock files_scope(m_files_lock); // m_layers too: a write may come from a worker thread
    if (m_layers.empty())
        return false;
    // As the index spells names: '/' (CInifile::save_as on POSIX, a path of Lua) and the case would miss the entry
    string_path name;
    NormalizeIndexName(name, virtual_name);
    file key;
    key.name = name;
    const auto I = m_files.find(key);
    if (I == m_files.end() || !I->layer)
        return false;

    const fs_layer* target = nullptr;
    for (auto it = m_layers.rbegin(); it != m_layers.rend() && !target; ++it)
        if ((*it)->writable)
            target = *it;
    if (target && 0 == strncmp(name, target->virtual_root, target->virtual_root_length))
    {
        strconcat(sizeof physical, physical, target->physical_root, name + target->virtual_root_length);
        return true;
    }
    // No writable layer (no location pack): the file goes where the name lies in the base - never into the folder of
    // an addon - and the layer keeps serving its own file over it. Once per name
    static xr_set<xr_string> reported; // under m_files_lock
    if (reported.insert(name).second)
    {
        Msg("~ FS: [%s] is served by the layer '%s': the write goes to the base, hidden while the layer is mounted",
            name, layer_id(I->layer));
    }
    return false;
}

// The layer a file written into its folder belongs to (w_close), with the name it takes; 0 - not a layer file
u16 CLocatorAPI::writable_layer_of(pcstr physical_name, string_path& virtual_name) const
{
    string_path name;
    NormalizeIndexName(name, physical_name);
    ScopeLock files_scope(m_files_lock); // m_layers: see writable_layer_name
    for (size_t i = 0; i < m_layers.size(); ++i)
    {
        const fs_layer& L = *m_layers[i];
        if (!L.writable)
            continue;
        string_path root;
        NormalizeIndexName(root, L.physical_root);
        const size_t length = xr_strlen(root);
        if (0 != strncmp(name, root, length))
            continue;
        strconcat(sizeof virtual_name, virtual_name, L.virtual_root, name + length);
        return u16(i + 1);
    }
    return 0;
}

bool CLocatorAPI::unmount_layer(pcstr id)
{
    const u16 index = find_layer(id);
    if (!index)
    {
        Msg("! FS: layer '%s' is not mounted", id);
        return false;
    }
    if (index != m_layers.size())
    {
        Msg("! FS: layer '%s' is not the top one: the layers mounted after it go first", id);
        return false;
    }

    // The DLTX / XMLOverride patch lookups depend on the layers: dropped after the lock is released (lock order)
    const PatchCacheReset patch_cache_reset;
    ScopeLock files_scope(m_files_lock);
    fs_layer* L = m_layers.back();

    // The covered entries come back (the name string stays the one of the live entry)
    for (const auto& [name, entry] : L->covered)
    {
        file key;
        key.name = name;
        const files_it I = m_files.find(key);
        if (I != m_files.end() && I->layer == index)
            const_cast<file&>(*I) = entry;
    }

    // The names the layer brought leave: the deepest first (a folder sorts before what it holds). A folder that
    // still holds something (a file written into it after the mount) stays, as an entry of the base.
    for (auto it = L->added.rbegin(); it != L->added.rend(); ++it)
    {
        file key;
        key.name = *it;
        const files_it I = m_files.find(key);
        if (I == m_files.end() || I->layer != index)
            continue;
        const size_t length = xr_strlen(I->name);
        if (I->name[length - 1] == _DELIMITER)
        {
            const files_it next = std::next(I);
            if (next != m_files.end() && 0 == strncmp(next->name, I->name, length))
            {
                const_cast<file&>(*I).layer = 0;
                continue;
            }
        }
        auto str = pstr(I->name);
        m_files.erase(I);
        xr_free(str);
    }

    Msg("FS: layer %u '%s' unmounted", index, id);
    m_layers.pop_back();
    xr_delete(L);
    return true;
}

u16 CLocatorAPI::find_layer(pcstr id) const
{
    for (size_t i = 0; i < m_layers.size(); ++i)
        if (0 == xr_strcmp(m_layers[i]->id.c_str(), id))
            return u16(i + 1);
    return 0;
}

pcstr CLocatorAPI::layer_id(u16 index) const
{
    return index && index <= m_layers.size() ? m_layers[index - 1]->id.c_str() : nullptr;
}

pcstr CLocatorAPI::layer_owner(u16 index) const
{
    if (!index || index > m_layers.size())
        return nullptr;
    const xr_string& owner = m_layers[index - 1]->owner;
    return owner.empty() ? nullptr : owner.c_str();
}

u16 CLocatorAPI::find_layer_of_owner(pcstr owner) const
{
    if (!owner || !owner[0])
        return 0;
    for (size_t i = m_layers.size(); i > 0; --i)
    {
        if (0 == xr_strcmp(m_layers[i - 1]->owner.c_str(), owner))
            return u16(i);
    }
    return 0;
}

bool CLocatorAPI::get_layer_stats(u16 index, layer_stats& out) const
{
    ScopeLock files_scope(m_files_lock);
    if (!index || index > m_layers.size())
        return false;
    const fs_layer& L = *m_layers[index - 1];
    out = {};
    out.files = L.files;
    out.private_files = u32(L.private_names.size());
    for (const fs_layer::alias_root& A : L.aliases)
        out.alias_files += A.files;
    out.covered_files = layer_covered_files(L);
    return true;
}

void CLocatorAPI::get_layer_covered(u16 index, xr_vector<layer_covered_entry>& out) const
{
    out.clear();
    ScopeLock files_scope(m_files_lock);
    if (!index || index > m_layers.size())
        return;
    const fs_layer& L = *m_layers[index - 1];
    for (const auto& [name, entry] : L.covered)
    {
        if (name[xr_strlen(name) - 1] == _DELIMITER)
            continue;
        const bool alias = std::any_of(L.aliases.begin(), L.aliases.end(),
            [name = name](const fs_layer::alias_root& A) { return layer_name_under(name, A); });
        if (alias)
            continue;
        file key;
        key.name = name;
        const auto I = m_files.find(key);
        out.push_back({ name, entry.layer, I != m_files.end() ? I->layer : u16(0) });
    }
}

void CLocatorAPI::get_base_files(pcstr path, xr_vector<xr_string>& out)
{
    out.clear();
    check_pathes();
    FS_Path* root_path = nullptr;
    if (!get_path(path, &root_path) || !root_path || !root_path->m_Path)
        return;
    const pcstr root = root_path->m_Path; // lower case, the trailing delimiter: as the index spells it
    const size_t root_length = xr_strlen(root);
    const auto take = [&](const file& entry) {
        const size_t length = xr_strlen(entry.name);
        if (entry.layer != 0 || length <= root_length || 0 != strncmp(entry.name, root, root_length) ||
            entry.name[length - 1] == _DELIMITER)
            return; // a layer's entry, another folder, a folder
        out.emplace_back(entry.name + root_length);
    };
    ScopeLock files_scope(m_files_lock);
    // The base entries no layer covers lie in the index; a covered one - in the layer right over it (the chain of
    // register_under_layers keeps each entry once)
    file key;
    key.name = root;
    for (auto I = m_files.lower_bound(key); I != m_files.end() && 0 == strncmp(I->name, root, root_length); ++I)
        take(*I);
    for (const fs_layer* L : m_layers)
    {
        for (const auto& [name, entry] : L->covered)
            take(entry);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

void CLocatorAPI::print_layer(u16 index, bool list, bool all) const
{
    ScopeLock files_scope(m_files_lock);
    layer_stats stats;
    if (!get_layer_stats(index, stats))
    {
        Msg("! FS: no layer %u", index);
        return;
    }
    const fs_layer& L = *m_layers[index - 1];
    const auto under_alias = [&L](pcstr name) {
        return std::any_of(L.aliases.begin(), L.aliases.end(),
            [name](const fs_layer::alias_root& A) { return layer_name_under(name, A); });
    };
    Msg("- FS: layer %u '%s' (addon '%s'): [%s] -> [%s]", index, L.id.c_str(),
        L.owner.empty() ? "-" : L.owner.c_str(), L.physical_root, L.virtual_root);
    Msg("-   public %u, private %u, replaced %u, under the alias roots %u", stats.files, stats.private_files,
        stats.covered_files, stats.alias_files);
    for (const fs_layer::alias_root& A : L.aliases)
        Msg("-   alias root [%s] -> [%s]: %u files", A.physical_root, A.virtual_root, A.files);
    if (!list)
        return;
    Msg("-   replaced (%u):", stats.covered_files);
    for (const auto& it : L.covered)
    {
        pcstr name = it.first;
        if (name[xr_strlen(name) - 1] == _DELIMITER || under_alias(name))
            continue;
        const bool relative = layer_name_under(name, L);
        Msg("-     %s (was: %s)", relative ? name + L.virtual_root_length : name,
            it.second.layer ? layer_id(it.second.layer) : "base");
    }
    Msg("-   private (%u):", stats.private_files);
    for (const xr_string& name : L.private_names)
        Msg("-     %s", name.c_str());
    if (!all)
        return;
    Msg("-   public (%u):", stats.files);
    for (const file& entry : m_files)
    {
        if (entry.layer != index || entry.name[xr_strlen(entry.name) - 1] == _DELIMITER ||
            !layer_name_under(entry.name, L) || under_alias(entry.name))
            continue;
        Msg("-     %s", entry.name + L.virtual_root_length);
    }
}

bool CLocatorAPI::physical_name(const file& desc, string_path& dest) const
{
    if (!desc.layer || desc.layer > m_layers.size())
        return false;
    const fs_layer& L = *m_layers[desc.layer - 1];
    // 14-addon-resource-scoping.md: an entry of an alias root
    for (const fs_layer::alias_root& A : L.aliases)
    {
        if (layer_name_under(desc.name, A))
        {
            strconcat(sizeof dest, dest, A.physical_root, desc.name + A.virtual_root_length);
            return true;
        }
    }
    VERIFY(0 == strncmp(desc.name, L.virtual_root, L.virtual_root_length));
    strconcat(sizeof dest, dest, L.physical_root, desc.name + L.virtual_root_length);
    return true;
}

// "Thumbs.db", ".svn", ".vs", the names ending with Thumbs.db, .VC.db, .VC.opendb, .sln, .pdb, .ipdb, .iobj: the rule of
// the library (xray::content_merge::IgnoredName), the one the folder scan of gw_merge plan follows
bool ignore_name(const char* _name) { return xray::content_merge::IgnoredName(_name); }

bool CLocatorAPI::layer_walk_skips(pcstr physical)
{
    if (!physical || !physical[0])
        return true;
    size_t end = xr_strlen(physical);
    while (end > 0 && (physical[end - 1] == '\\' || physical[end - 1] == '/'))
        --end; // a folder given with its trailing delimiter
    size_t begin = end;
    while (begin > 0 && physical[begin - 1] != '\\' && physical[begin - 1] != '/')
        --begin;
    const xr_string name(physical + begin, end - begin);
    // The leaf rules of the library (xray::content_merge::WalkSkipsEntry: gw_merge plan scans the folders by them)
#if defined(XR_PLATFORM_WINDOWS)
    if (xray::content_merge::WalkSkipsEntry(name, false))
        return true;
    // As _wfindfirst of layer_walk reports it
    const DWORD attributes = GetFileAttributesW(XRay::Utf8::ToWide(xr_string(physical, end).c_str()).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
#else
    return xray::content_merge::WalkSkipsEntry(name, xray::content_merge::HiddenByName(name));
#endif
}

void CLocatorAPI::ProcessOne(pcstr path, const xr_finddata_t& entry)
{
    ZoneScoped;

    string_path N;
#if defined(XR_PLATFORM_WINDOWS)
    xr_strcpy(N, sizeof N, path);
    xr_strcat(N, entry.name);
#elif defined(XR_PLATFORM_POSIX)
    xr_strcpy(N, sizeof N, entry.name);
#else
#   error Specify code path for your platform
#endif
    xr_fs_strlwr(N);

    bool ignore = ignore_name(N);

    if (ignore)
        return;

    if (entry.attrib & _A_HIDDEN)
        return;

    if (entry.attrib & _A_SUBDIR)
    {
        if (bNoRecurse)
            return;
        if (0 == xr_strcmp(entry.name, "."))
            return;
        if (0 == xr_strcmp(entry.name, ".."))
            return;
        if (path[xr_strlen(path) - 1] != _DELIMITER || path[xr_strlen(path) - 1] != '/')
            xr_strcat(N, DELIMITER);
        Register(N, VFS_STANDARD_FILE, 0, 0, entry.size, entry.size, (u32)entry.time_write);
        Recurse(N);
    }
    else
    {
        if (strext(N) && (0 == strncmp(strext(N), ".db", 3) || 0 == strncmp(strext(N), ".xdb", 4)))
            ProcessArchive(N);
        else
            Register(N, VFS_STANDARD_FILE, 0, 0, entry.size, entry.size, (u32)entry.time_write);
    }
}

// we need to check for file existance
// because Unicode file names can
// be interpolated by FindNextFile()

bool ignore_path(pcstr _path)
{
#if defined(XR_PLATFORM_WINDOWS)
    const std::wstring wpath = XRay::Utf8::ToWide(_path);
    HANDLE h = CreateFileW(wpath.c_str(), 0, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_READONLY | FILE_FLAG_NO_BUFFERING, nullptr);

    if (h != INVALID_HANDLE_VALUE)
    {
        CloseHandle(h);
        return false;
    }
    else
        return true;
#elif defined(XR_PLATFORM_POSIX)
    pstr conv_path = xr_strdup(_path);
    convert_path_separators(conv_path);
    int h = ::open(conv_path, O_RDONLY | O_TRUNC, S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
    xr_free(conv_path);
    if (h != -1)
    {
        ::close(h);
        return false;
    }
    else
        return true;
#else
#   error Select or add implementation for your platform
#endif
}

bool CLocatorAPI::Recurse(pcstr path)
{
    ZoneScoped;

    IndexState& state = *m_index_state;
    string_path key; // the directory as the index names it
    NormalizeIndexName(key, path);

    LazyRoot* lazy = find_lazy_root(key);
    if (lazy && state.initializing)
    {
        // 50z1: an appdata cache, enumerated on demand (lazy_register / lazy_scan). Only the folder itself, the way
        // the walk leaves it ("insert self" below).
        ++state.dirs_lazy;
        if (path[0] != '\0')
            Register(path, VFS_STANDARD_FILE, 0, 0, 0, 0, 0);
        return true;
    }

    if (state.initializing)
    {
        // 50z1: already enumerated through another alias of fsgame.ltx (textures, meshes, sounds... under
        // $game_data$). The second walk would register the same entries with the same data: the loose files of a
        // folder do not change between two lines of fsgame.ltx, an archive entry over a loose one clears the memo
        // (Register), and the folder entries end up as "insert self" either way.
        const auto it = state.enumerated.find(key);
        if (it != state.enumerated.end() && (it->second || bNoRecurse))
        {
            ++state.dirs_repeated;
            return true;
        }
    }

    string_path scanPath = { 0 };
#if !defined(XR_PLATFORM_WINDOWS)
    xr_strcpy(scanPath, sizeof scanPath, path);
    xr_strcat(scanPath, ".xrignore");
    struct stat buffer;
    if (!stat(scanPath, &buffer))
        return true;
#endif
    // Windows: .xrignore is looked for in the enumeration below instead of a stat per folder (one more lookup on
    // the disk for every folder, a miss almost always)
    bool xrignore = false;
    xr_strcpy(scanPath, sizeof scanPath, path);
    xr_strcat(scanPath, "*");
    xr_finddata_t findData;
    convert_path_separators(scanPath);
#ifdef XR_PLATFORM_WINDOWS
    const std::wstring wscanPath = XRay::Utf8::ToWide(scanPath);
    _wfinddata64i32_t wfindData{};
    intptr_t handle = _wfindfirst(wscanPath.c_str(), &wfindData);
    if (handle == -1)
        return false;
#elif defined(XR_PLATFORM_POSIX)

    glob_t globbuf;

    globbuf.gl_offs = 256;
    int result = glob(scanPath, GLOB_NOSORT, NULL, &globbuf);

    if(0 != result)
        return false;

    intptr_t handle = globbuf.gl_pathc - 1;
#else
#   error Select or add implementation for your platform
#endif

    rec_files.reserve(256);
    size_t oldSize = rec_files.size();
    intptr_t done = handle;
    while (done != -1)
    {
#if defined(XR_PLATFORM_WINDOWS)
        findData.attrib = wfindData.attrib;
        findData.size = static_cast<_fsize_t>(wfindData.size);
        findData.time_create = wfindData.time_create;
        findData.time_access = wfindData.time_access;
        findData.time_write = wfindData.time_write;
        {
            const xr_string utf8Name = XRay::Utf8::FromWide(wfindData.name);
            xr_strcpy(findData.name, sizeof findData.name, utf8Name.c_str());
        }
#elif defined(XR_PLATFORM_POSIX)
        xr_strcpy(findData.name, globbuf.gl_pathv[handle - done]);
        struct stat fi;
        stat(findData.name, &fi);
        findData.size = fi.st_size;
#   ifdef XR_PLATFORM_APPLE
        findData.time_access = fi.st_atimespec.tv_sec;
        findData.time_create = fi.st_ctimespec.tv_sec;
        findData.time_write = fi.st_mtimespec.tv_sec;
#   else
        findData.time_access = fi.st_atim.tv_sec;
        findData.time_create = fi.st_ctim.tv_sec;
        findData.time_write = fi.st_mtim.tv_sec;
#   endif
        switch (fi.st_mode & S_IFMT)
        {
        case S_IFDIR: findData.attrib = _A_SUBDIR; break;
        case S_IFREG: findData.attrib = 0;         break; // File
        default:      findData.attrib = _A_HIDDEN; break; // Skip
        }
        restore_path_separators(findData.name);
#else
#   error Select or add implementation for your platform
#endif
#ifdef XR_PLATFORM_WINDOWS
        if (0 == xr_stricmp(findData.name, ".xrignore"))
            xrignore = true;
#endif
        string1024 fullPath;
        bool ignore = false;
        if (m_Flags.test(flNeedCheck))
        {
#ifdef XR_PLATFORM_WINDOWS
            xr_strcpy(fullPath, sizeof fullPath, path);
            xr_strcat(fullPath, findData.name);
            ignore = ignore_name(findData.name) || ignore_path(fullPath);
#elif defined(XR_PLATFORM_POSIX)
            xr_strcpy(fullPath, sizeof fullPath, findData.name); // glob return full path to file
            ignore = ignore_name(findData.name);
#else
#   error Select or add implementation for your platform
#endif
        }
        else
        {
            ignore = ignore_name(findData.name);
        }
        if (!ignore)
            rec_files.push_back(findData);
#ifdef XR_PLATFORM_WINDOWS
        done = _wfindnext(handle, &wfindData);
#elif defined(XR_PLATFORM_POSIX)
        done--;
#else
#   error Select or add implementation for your platform
#endif
    }
#ifdef XR_PLATFORM_WINDOWS
    _findclose(handle);
#elif defined(XR_PLATFORM_POSIX)
    globfree(&globbuf);
#else
#   error Select or add implementation for your platform
#endif
    if (xrignore)
    {
        // The folder asks to be left out: nothing of it is registered, the folder itself either
        rec_files.erase(rec_files.begin() + oldSize, rec_files.end());
        return true;
    }
    if (state.initializing)
        ++state.dirs_enumerated;

    size_t newSize = rec_files.size();
    if (newSize > oldSize)
    {
        std::sort(rec_files.begin() + oldSize, rec_files.end(), [](const xr_finddata_t& x, const xr_finddata_t& y)
        {
            return xr_strcmp(x.name, y.name) < 0;
        });
        for (size_t i = oldSize; i < newSize; i++) // Don't replace this with range-based for!
            ProcessOne(path, rec_files[i]); // only index-based for can work correctly here
        rec_files.erase(rec_files.begin() + oldSize, rec_files.end());
    }
    // insert self
    if (path[0] != '\0')
        Register(path, VFS_STANDARD_FILE, 0, 0, 0, 0, 0);

    if (state.initializing)
    {
        bool& recursive = state.enumerated[key];
        recursive = recursive || !bNoRecurse;
    }
    else if (lazy && !bNoRecurse && 0 == xr_strcmp(key, lazy->path))
    {
        // A lazy appdata cache walked in full (lazy_scan, rescan_path): the index has all of it now
        lazy->scanned.store(true, std::memory_order_release);
    }

    return true;
}

CLocatorAPI::LazyRoot* CLocatorAPI::find_lazy_root(pcstr normalized_name) const
{
    for (size_t i = 0; i < m_index_state->lazy_count; ++i)
    {
        LazyRoot& root = m_index_state->lazy[i];
        if (root.scanned.load(std::memory_order_acquire))
            continue;
        if (0 == strncmp(normalized_name, root.path, root.length))
            return &root;
    }
    return nullptr;
}

// 50z1: an index miss inside an appdata cache the startup scan left out. Asks the OS about this one name and
// registers what the startup walk would have registered for it (a visible file or folder, the same size and time:
// the same CRT call on Windows, the same stat on the other platforms). True when the name is in the index now.
// Not seen here, unlike the walk: a .xrignore or a hidden folder between the cache root and the name.
bool CLocatorAPI::lazy_register(pcstr name)
{
    if (0 == m_index_state->lazy_count || !name || !name[0])
        return false;
    // Every miss of FS.exist comes here (textures are looked for in several aliases): the cheap test first
    if (!find_lazy_root(name))
        return false;

    string_path normalized;
    NormalizeIndexName(normalized, name);
    if (0 != xr_strcmp(normalized, name))
        return false; // the index would not have matched this spelling either
    if (ignore_name(normalized))
        return false; // ProcessOne drops these

    const size_t length = xr_strlen(normalized);
    const bool folder_name = normalized[length - 1] == _DELIMITER;
    string_path os_name;
    xr_strcpy(os_name, sizeof os_name, normalized);
    if (folder_name)
        os_name[length - 1] = '\0';

#if defined(XR_PLATFORM_WINDOWS)
    _wfinddata64i32_t data{};
    const intptr_t handle = _wfindfirst(XRay::Utf8::ToWide(os_name).c_str(), &data);
    if (handle == -1)
        return false;
    _findclose(handle);
    if (data.attrib & _A_HIDDEN)
        return false;
    const bool folder = (data.attrib & _A_SUBDIR) != 0;
    const u32 size = static_cast<_fsize_t>(data.size);
    const u32 time_write = (u32)data.time_write;
#elif defined(XR_PLATFORM_POSIX)
    convert_path_separators(os_name);
    struct stat fi;
    if (0 != stat(os_name, &fi))
        return false;
    if ((fi.st_mode & S_IFMT) != S_IFDIR && (fi.st_mode & S_IFMT) != S_IFREG)
        return false; // "hidden" for the walk
    const bool folder = (fi.st_mode & S_IFMT) == S_IFDIR;
    const u32 size = static_cast<_fsize_t>(fi.st_size);
#   ifdef XR_PLATFORM_APPLE
    const u32 time_write = (u32)fi.st_mtimespec.tv_sec;
#   else
    const u32 time_write = (u32)fi.st_mtim.tv_sec;
#   endif
#else
#   error Select or add implementation for your platform
#endif

    if (folder != folder_name)
        return false; // a folder is named with the trailing delimiter in the index, a file without

    // The folders between the cache root and the name first, as the walk leaves them ("insert self"): Register would
    // add the missing ones with another modif
    const LazyRoot* root = find_lazy_root(normalized);
    for (size_t pos = root ? root->length : length; pos + 1 < length; ++pos)
    {
        if (normalized[pos] != _DELIMITER)
            continue;
        string_path parent;
        xr_strcpy(parent, sizeof parent, normalized);
        parent[pos + 1] = '\0';
        Register(parent, VFS_STANDARD_FILE, 0, 0, 0, 0, 0);
    }

    if (folder)
        Register(normalized, VFS_STANDARD_FILE, 0, 0, 0, 0, 0); // "insert self" of the walk
    else
        Register(normalized, VFS_STANDARD_FILE, 0, 0, size, size, time_write); // ProcessOne
    return true;
}

// 50z1: a listing over (or inside) an appdata cache the startup scan left out: the cache is enumerated now, once,
// so the listing sees what the startup index would have had.
void CLocatorAPI::lazy_scan(pcstr path, bool root_only)
{
    if (0 == m_index_state->lazy_count || !path)
        return;

    string_path normalized;
    NormalizeIndexName(normalized, path);
    const size_t length = xr_strlen(normalized);

    for (size_t i = 0; i < m_index_state->lazy_count; ++i)
    {
        LazyRoot& root = m_index_state->lazy[i];
        if (root.scanned.load(std::memory_order_acquire))
            continue;
        // The listing is inside the cache, or the cache is inside the listed tree (a listing matches entries by
        // the prefix). A root-only listing above the cache sees only its folder entry, which is registered.
        const bool inside = 0 == strncmp(normalized, root.path, root.length);
        const bool above = !root_only && length < root.length && 0 == strncmp(normalized, root.path, length);
        if (!inside && !above)
            continue;

        ScopeLock files_scope(m_files_lock); // Recurse -> Register locks it again: recursive
        if (root.scanned.load(std::memory_order_acquire))
            continue; // another thread was first
        const bool no_recurse = bNoRecurse;
        bNoRecurse = false;
        Recurse(root.path); // sets root.scanned when the folder is there
        bNoRecurse = no_recurse;
    }
}

CLocatorAPI::files_it CLocatorAPI::file_find_it_lazy(pcstr n)
{
    files_it it = file_find_it(n);
    if (it == m_files.end() && lazy_register(n))
        it = file_find_it(n);
    return it;
}

bool file_handle_internal(pcstr file_name, size_t& size, int& file_handle);
void* FileDownload(pcstr file_name, const int& file_handle, size_t& file_size);

void CLocatorAPI::setup_fs_path(pcstr fs_name, string_path& fs_path)
{
    xr_strcpy(fs_path, fs_name ? fs_name : "");
    pstr slash = strrchr(fs_path, _DELIMITER);
    if (!slash)
        slash = strrchr(fs_path, '/');
    if (!slash)
    {
        xr_strcpy(fs_path, "");
        return;
    }

    *(slash + 1) = 0;
}

void CLocatorAPI::setup_fs_path(pcstr fs_name)
{
    string_path fs_path;
    setup_fs_path(fs_name, fs_path);

    string_path full_current_directory;

#if defined(XR_PLATFORM_WINDOWS)
    _fullpath(full_current_directory, fs_path, sizeof full_current_directory);
#elif defined(XR_PLATFORM_POSIX)
    if (SDL_strlen(fs_path) != 0)
    {
        char *tmp_path = realpath(fs_path, NULL);
        CHECK_OR_EXIT(tmp_path && tmp_path[0],
            make_string("Cannot get realpath for \"%s\": %s", fs_path, strerror(errno)));
        SDL_strlcpy(full_current_directory, tmp_path, sizeof full_current_directory);
        free(tmp_path);
    }
    else
    {
        // If the fs ltx exists in the current working directory use it, if not use the perf path
        if (access(FSLTX, F_OK) == 0)
            getcwd(full_current_directory, sizeof full_current_directory);
        else
        {
            char* pref_path;
            if (strstr(Core.Params, "-shoc") || strstr(Core.Params, "-soc"))
                pref_path = SDL_GetPrefPath("GSC Game World", "S.T.A.L.K.E.R. - Shadow of Chernobyl");
            else if (strstr(Core.Params, "-cs"))
                pref_path = SDL_GetPrefPath("GSC Game World", "S.T.A.L.K.E.R. - Clear Sky");
            else
                pref_path = SDL_GetPrefPath("GSC Game World", "S.T.A.L.K.E.R. - Call of Pripyat");

            /* A final decision must be made regarding the changed resources. Since only OpenGL shaders remain mandatory for Linux for the entire trilogy,
             * I propose adding shaders from <CMAKE_INSTALL_FULL_DATAROOTDIR>/openxray/gamedata/shaders so that we remove unnecessary questions from users who want to start
             * the game using resources not from the proposed ~/.local/share/GSC Game World/Game in this case, this section of code can be safely removed */
            chdir(pref_path);
            static constexpr pcstr install_dir = CMAKE_INSTALL_FULL_DATAROOTDIR;
            string_path tmp, tmp_link;
            xr_sprintf(tmp, "%sfsgame.ltx", pref_path);
            struct stat statbuf;
            ZeroMemory(&statbuf, sizeof(statbuf));
            /* First check if following symlinks returns success.
             * If it doesn't, additionally check if not following symlinks is successful (catches symlink itself being broken),
             * -> delete the symlink if it is broken.
             * Then, make a new symlink to our resources.
             * TODO This doesn't account for other stat errors (EACCES, ENAMETOOLONG, ENOENT caused by missing path component) */
            int res = stat(tmp, &statbuf);
            if (res != 0)
            {
                ZeroMemory(&statbuf, sizeof(statbuf));
                res = lstat(tmp, &statbuf);
                if (res == 0)
                    xr_unlink(tmp);
                xr_sprintf(tmp_link, "%s/openxray/fsgame.ltx", install_dir);
                symlink(tmp_link, tmp);
            }
            xr_sprintf(tmp, "%sgamedata/shaders/gl", pref_path);
            ZeroMemory(&statbuf, sizeof(statbuf));
            res = stat(tmp, &statbuf);
            if (res != 0)
            {
                ZeroMemory(&statbuf, sizeof(statbuf));
                res = lstat(tmp, &statbuf);
                if (res == 0)
                    xr_unlink(tmp);
                else
                {
                    mkdir("gamedata", S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH);
                    mkdir("gamedata/shaders", S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH);
                }
                xr_sprintf(tmp_link, "%s/openxray/gamedata/shaders/gl", install_dir);
                symlink(tmp_link, tmp);
            }

            SDL_strlcpy(full_current_directory, pref_path, sizeof full_current_directory);
            SDL_free(pref_path);
        }
    }
#else
#   error Select or add implementation for your platform
#endif

    FS_Path* path = xr_new<FS_Path>(full_current_directory, "", "", "", 0);
    m_paths.emplace(xr_strdup("$fs_root$"), path);

    Msg("$fs_root$ = %s", full_current_directory);
}

IReader* CLocatorAPI::setup_fs_ltx(pcstr fs_name)
{
    setup_fs_path(fs_name);

    // if (m_Flags.is(flTargetFolderOnly)) {
    // append_path ("$fs_root$", "", 0, FALSE);
    // return (0);
    // }

    pcstr fs_file_name = FSLTX;
    if (fs_name && *fs_name)
        fs_file_name = fs_name;

    Log("using fs-ltx", fs_file_name);

    int file_handle;
    size_t file_size;
    CHECK_OR_EXIT(file_handle_internal(fs_file_name, file_size, file_handle),
        make_string("Cannot open file \"%s\".\nCheck your working folder.", fs_file_name));

    void* buffer = FileDownload(fs_file_name, file_handle, file_size);
    IReader* result = xr_new<CTempReader>(buffer, file_size, 0);

#ifdef DEBUG
    if (result && m_Flags.is(flBuildCopy | flReady))
        copy_file_to_build(result, fs_file_name);
#endif // DEBUG

    if (m_Flags.test(flDumpFileActivity))
        _register_open_file(result, fs_file_name);

    return result;
}

void CLocatorAPI::_initialize(u32 flags, pcstr target_folder, pcstr fs_name)
{
    ZoneScoped;

    char _delimiter = '|'; //','
    if (m_Flags.is(flReady))
        return;
    CTimer t;
    t.Start();
    Log("Initializing File System...");
    const size_t M1 = Memory.mem_usage();

    m_Flags.set(flags, true);

    // scan root directory
    string4096 buf;

    // append application path
    if (m_Flags.is(flScanAppRoot))
        append_path("$app_root$", Core.ApplicationPath, nullptr, false);

    //-----------------------------------------------------------
    // append application data path
    // target folder
    if (m_Flags.is(flTargetFolderOnly))
    {
        append_path("$target_folder$", target_folder, nullptr, true);
    }
    else
    {
        ZoneScopedN("Process FS ltx");
        IReader* pFSltx = setup_fs_ltx(fs_name);
        m_index_state->initializing = true; // 50z1: Recurse skips the folders already enumerated

        // append all pathes
        string_path id, root, add, def, capt;
        pcstr lp_add, lp_def, lp_capt;
        string16 b_v;
        string4096 temp;

        while (!pFSltx->eof())
        {
            ZoneScopedN("Read string");

            pFSltx->r_string(buf, sizeof buf);
            if (buf[0] == ';')
                continue;

            _GetItem(buf, 0, id, '=');

            if (!m_Flags.is(flBuildCopy) && 0 == xr_strcmp(id, "$build_copy$"))
                continue;

            _GetItem(buf, 1, temp, '=');
            int cnt = _GetItemCount(temp, _delimiter);
            R_ASSERT2(cnt >= 3, temp);
            u32 fl = 0;
            _GetItem(temp, 0, b_v, _delimiter);

            if (CInifile::isBool(b_v))
                fl |= FS_Path::flRecurse;

            _GetItem(temp, 1, b_v, _delimiter);
            if (CInifile::isBool(b_v))
                fl |= FS_Path::flNotif;

            _GetItem(temp, 2, root, _delimiter);
            _GetItem(temp, 3, add, _delimiter);
            _GetItem(temp, 4, def, _delimiter);
            _GetItem(temp, 5, capt, _delimiter);
            xr_strlwr(id);

            xr_fs_strlwr(root);
            lp_add = cnt >= 4 ? xr_fs_strlwr(add) : 0;
            lp_def = cnt >= 5 ? def : 0;
            lp_capt = cnt >= 6 ? capt : 0;

            auto p_it = m_paths.find(root);

            FS_Path* P = xr_new<FS_Path>(p_it != m_paths.end() ? p_it->second->m_Path : root, lp_add, lp_def, lp_capt, fl);
            bNoRecurse = !(fl & FS_Path::flRecurse);
            if (0 == xr_strcmp(id, "$app_data_root$") && (fl & FS_Path::flRecurse))
            {
                // 50z1: the appdata caches are indexed on demand (LAZY_APPDATA_DIRS). Only when appdata is indexed
                // recursively: otherwise the index never had them and nothing changes.
                IndexState& state = *m_index_state;
                state.lazy_count = 0;
                for (pcstr dir : LAZY_APPDATA_DIRS)
                {
                    LazyRoot& lazy = state.lazy[state.lazy_count++];
                    string_path lazy_path;
                    strconcat(sizeof lazy_path, lazy_path, P->m_Path, dir, DELIMITER);
                    NormalizeIndexName(lazy.path, lazy_path);
                    lazy.length = xr_strlen(lazy.path);
                    lazy.scanned.store(false, std::memory_order_relaxed);
                }
            }
            VerifyPath(P->m_Path);
            Recurse(P->m_Path);
            auto I = m_paths.emplace(xr_strdup(id), P);
#ifndef DEBUG
            m_Flags.set(flCacheFiles, false);
#endif // DEBUG

            CHECK_OR_EXIT(I.second,
                "The file 'fsgame.ltx' is corrupted (it contains duplicated lines).\n"
                "Please reinstall the game or fix the problem manually.");
        }
        r_close(pFSltx);
        R_ASSERT(path_exist("$app_data_root$"));

        IndexState& state = *m_index_state;
        state.initializing = false;
        state.enumerated.clear();
        Msg("FS: index - %u folders enumerated, %u repeated walks skipped, %u walks into appdata caches left for "
            "the lookups", state.dirs_enumerated, state.dirs_repeated, state.dirs_lazy);
    };

    const size_t M2 = Memory.mem_usage();
    Msg("FS: %zu files cached %zu archives, %zuKb memory used.", m_files.size(), m_archives.size(), (M2 - M1) / 1024);
    xray::hw::detail::NoteFsCounters(u32(m_files.size()), u32(m_archives.size())); // for the "* [hw] disk" line

    m_Flags.set(flReady, true);

    Msg("Init FileSystem %f sec", t.GetElapsed_sec());
    xray::StartupMark("fs_index");
    //-----------------------------------------------------------
    if (strstr(Core.Params, "-overlaypath"))
    {
        string1024 c_newAppPathRoot;
        sscanf(strstr(Core.Params, "-overlaypath ") + 13, "%[^ ] ", c_newAppPathRoot);
        FS_Path* pLogsPath = get_path("$logs$");
        FS_Path* pAppdataPath = get_path("$app_data_root$");
        FS_Path* pChecksPath = get_path("$checks$");
        FS_Path* pDictionariesPath = get_path("$dictionaries$");

        if (pLogsPath)
            pLogsPath->_set_root(c_newAppPathRoot);
        if (pAppdataPath)
        {
            pAppdataPath->_set_root(c_newAppPathRoot);
            rescan_path(pAppdataPath->m_Path, pAppdataPath->m_Flags.is(FS_Path::flRecurse));
        }
    }

    rec_files.clear();
    //-----------------------------------------------------------

    CreateLog(nullptr != strstr(Core.Params, "-nolog"));
    xray::StartupMark("log_open"); // with the history of the previous runs (-log_history)
    xrDebug::OnFilesystemInitialized();

    if (strstr(Core.Params, "-checks"))
    {
        dir_delete("$checks$", "", true);
        dir_delete("$dictionaries$", "", true);
    }
}

void CLocatorAPI::_destroy()
{
    ZoneScoped;

    for (auto& it : m_files)
    {
        auto str = pstr(it.name);
        xr_free(str);
    }
    m_files.clear();
    for (fs_layer* L : m_layers) // the names they keep were the ones of m_files
        xr_delete(L);
    m_layers.clear();

    for (auto& it : m_paths)
    {
        auto str = pstr(it.first);
        xr_free(str);
        xr_delete(it.second);
    }
    m_paths.clear();

    for (auto& it : m_archives)
    {
        xr_delete(it.header);
        it.close();
    }
    m_archives.clear();

    _dump_open_files(1);
    CloseLog();
}

const CLocatorAPI::file* CLocatorAPI::GetFileDesc(pcstr path)
{
    string_path temp;
    auto it = file_find_it_lazy(path);
    if (path[0] == '$')
    {
        update_path(temp, path, "");
        it = file_find_it_lazy(temp);
    }
    return it != m_files.end() ? &*it : nullptr;
}

FileStatus CLocatorAPI::exist(pcstr fn, FSType fsType /*= FSType::Virtual*/)
{
    // Bitmask check: the requested fsType must include the flag.
    // NB: '|' was wrong here — (Any|Virtual) != Virtual, so FSType::Any
    // (Virtual|External) always fell through and never found any file.
    if ((fsType & FSType::Virtual) == FSType::Virtual)
    {
        auto it = file_find_it_lazy(fn); // 50z1: an appdata cache answers from the disk on a miss
        if (it != m_files.end())
            return FileStatus(true, false);
    }
    if ((fsType & FSType::External) == FSType::External)
    {
        struct stat buffer;
        return FileStatus(stat(fn, &buffer) == 0, true);
    }
    return FileStatus(false, false);
}

FileStatus CLocatorAPI::exist(pcstr path, pcstr name, FSType fsType /*= FSType::Virtual*/)
{
    string_path temp;
    update_path(temp, path, name);
    return exist(temp, fsType);
}

FileStatus CLocatorAPI::exist(string_path& fn, pcstr path, pcstr name, FSType fsType /*= FSType::Virtual*/)
{
    update_path(fn, path, name);
    return exist(fn, fsType);
}

FileStatus CLocatorAPI::exist(
    string_path& fn, pcstr path, pcstr name, pcstr ext, FSType fsType /*= FSType::Virtual*/)
{
    string_path nm;
    strconcat(sizeof nm, nm, name, ext);
    update_path(fn, path, nm);
    return exist(fn, fsType);
}

xr_vector<pstr>* CLocatorAPI::file_list_open(pcstr initial, pcstr folder, u32 flags)
{
    string_path N;
    R_ASSERT(initial && initial[0]);
    update_path(N, initial, folder);
    return file_list_open(N, flags);
}

xr_vector<pstr>* CLocatorAPI::file_list_open(pcstr _path, u32 flags)
{
    R_ASSERT(_path);
    VERIFY(flags);
    check_pathes();

    string_path N;

    if (path_exist(_path))
        update_path(N, _path, "");
    else
        xr_strcpy(N, sizeof N, _path);
    lazy_scan(N, (flags & FS_RootOnly) != 0); // 50z1

    file desc;
    desc.name = N;
    ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md: the search and the walk below
    files_it I = m_files.find(desc);
    if (I == m_files.end())
        return nullptr;

    xr_vector<char*>* dest = xr_new<xr_vector<char*>>();

    size_t base_len = xr_strlen(N);
    for (++I; I != m_files.end(); ++I)
    {
        const file& entry = *I;
        if (0 != strncmp(entry.name, N, base_len))
            break; // end of list
        const char* end_symbol = entry.name + xr_strlen(entry.name) - 1;
        if (*end_symbol != _DELIMITER)
        {
            // file
            if ((flags & FS_ListFiles) == 0)
                continue;

            const char* entry_begin = entry.name + base_len;
            if (flags & FS_RootOnly && strchr(entry_begin, _DELIMITER))
                continue; // folder in folder
            dest->push_back(xr_strdup(entry_begin));
            pstr fname = dest->back();
            if (flags & FS_ClampExt)
                if (nullptr != strext(fname))
                    *strext(fname) = 0;
        }
        else
        {
            // folder
            if ((flags & FS_ListFolders) == 0)
                continue;
            const char* entry_begin = entry.name + base_len;

            if (flags & FS_RootOnly && strchr(entry_begin, _DELIMITER) != end_symbol)
                continue; // folder in folder

            dest->push_back(xr_strdup(entry_begin));
        }
    }
    return dest;
}

void CLocatorAPI::file_list_close(xr_vector<pstr>*& lst)
{
    if (lst)
    {
        for (xr_vector<char*>::iterator I = lst->begin(); I != lst->end(); ++I)
            xr_free(*I);
        xr_delete(lst);
    }
}

size_t CLocatorAPI::file_list(FS_FileSet& dest, pcstr path, u32 flags /*= FS_ListFiles*/, pcstr mask /*= nullptr*/)
{
    R_ASSERT(path);
    VERIFY(flags);
    check_pathes();

    string_path N;
    if (path_exist(path))
        update_path(N, path, "");
    else
        xr_strcpy(N, sizeof N, path);
    lazy_scan(N, (flags & FS_RootOnly) != 0); // 50z1

    file desc;
    desc.name = N;
    ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md: the search and the walk below
    files_it I = m_files.find(desc);
    if (I == m_files.end())
        return 0;

    xr_vector<xr_string> masks;
    _SequenceToList(masks, mask);
    bool b_mask = !masks.empty();

    size_t base_len = xr_strlen(N);
    for (++I; I != m_files.end(); ++I)
    {
        const file& entry = *I;
        if (0 != strncmp(entry.name, N, base_len))
            break; // end of list
        pcstr end_symbol = entry.name + xr_strlen(entry.name) - 1;
        if (*end_symbol != _DELIMITER)
        {
            // file
            if ((flags & FS_ListFiles) == 0)
                continue;
            pcstr entry_begin = entry.name + base_len;
            if (flags & FS_RootOnly && strchr(entry_begin, _DELIMITER))
                continue; // folder in folder
            // check extension
            if (b_mask)
            {
                bool bOK = false;
                for (const auto& it : masks)
                {
                    if (PatternMatch(entry_begin, it.c_str()))
                    {
                        bOK = true;
                        break;
                    }
                }
                if (!bOK)
                    continue;
            }
            FS_File file;
            if (flags & FS_ClampExt)
                file.name = EFS.ChangeFileExt(entry_begin, "");
            else
                file.name = entry_begin;
            u32 fl = entry.vfs != VFS_STANDARD_FILE ? FS_File::flVFS : 0;
            file.size = entry.size_real;
            file.time_write = entry.modif;
            file.attrib = fl;
            dest.insert(file);
        }
        else
        {
            // folder
            if ((flags & FS_ListFolders) == 0)
                continue;
            pcstr entry_begin = entry.name + base_len;

            if (flags & FS_RootOnly && strchr(entry_begin, _DELIMITER) != end_symbol)
                continue; // folder in folder
            u32 fl = FS_File::flSubDir | (entry.vfs ? FS_File::flVFS : 0);
            dest.insert(FS_File(entry_begin, entry.size_real, entry.modif, fl));
        }
    }
    return dest.size();
}

void CLocatorAPI::check_cached_files(pstr fname, const size_t& fname_size, const file& desc, pcstr& source_name)
{
    string_path fname_copy;
    if (m_paths.size() <= 1)
        return;

    if (!path_exist("$server_root$"))
        return;

    pcstr path_base = get_path("$server_root$")->m_Path;
    size_t len_base = xr_strlen(path_base);
    pcstr path_file = fname;
    const size_t len_file = xr_strlen(path_file);
    if (len_file <= len_base)
        return;

    if (len_base == 1 && *path_base == _DELIMITER)
        len_base = 0;

    if (0 != memcmp(path_base, fname, len_base))
        return;

    bool bCopy = false;

    string_path fname_in_cache;
    update_path(fname_in_cache, "$cache$", path_file + len_base);
    files_it fit = file_find_it(fname_in_cache);
    if (fit != m_files.end())
    {
        // use
        const file& fc = *fit;
        if (fc.size_real == desc.size_real && fc.modif == desc.modif)
        {
            // use
        }
        else
        {
            // copy & use
            Msg("copy: db[%X],cache[%X] - '%s', ", desc.modif, fc.modif, fname);
            bCopy = true;
        }
    }
    else
    {
        // copy & use
        bCopy = true;
    }

    bool redirect_to_cache = true;
    // copy if need
    if (bCopy)
    {
        IReader* _src = nullptr;
        if (desc.size_real < 256 * 1024)
            _src = TryCreateDiskFileReader(fname);
        else
            _src = CVirtualFileReader::TryOpen(fname);
        if (!_src)
            _src = TryCreateDiskFileReader(fname);
        if (!_src)
        {
            Msg("! check_cached_files: cannot read source for cache copy, using original path [%s]", fname);
            redirect_to_cache = false;
        }
        else
        {
            IWriter* _dst = xr_new<CFileWriter>(fname_in_cache, false);
            _dst->w(_src->pointer(), _src->length());
            xr_delete(_dst);
            xr_delete(_src);
            set_file_age(fname_in_cache, desc.modif);
            Register(fname_in_cache, VFS_STANDARD_FILE, 0, 0, desc.size_real, desc.size_real, desc.modif);
        }
    }

    // Use
    source_name = &fname_copy[0];
    xr_strcpy(fname_copy, sizeof fname_copy, fname);
    if (redirect_to_cache)
        xr_strcpy(fname, fname_size, fname_in_cache);
}

void CLocatorAPI::file_from_cache_impl(IReader*& R, pstr fname, const file& desc)
{
    if (desc.size_real < 16 * 1024)
    {
        R = TryCreateDiskFileReader(fname);
        if (!R)
            Msg("! file_from_cache_impl: cannot open small file [%s]", fname);
        return;
    }

    R = CVirtualFileReader::TryOpen(fname);
    if (!R)
    {
        Msg("! file_from_cache_impl: mmap failed, full-buffer read [%s]", fname);
        R = TryCreateDiskFileReader(fname);
    }
}

void CLocatorAPI::file_from_cache_impl(CStreamReader*& R, pstr fname, const file& desc)
{
    CFileStreamReader* r = xr_new<CFileStreamReader>();
    r->construct(fname, BIG_FILE_READER_WINDOW_SIZE);
    R = r;
}

template <typename T> void CLocatorAPI::file_from_cache(T*& R, pstr fname, const size_t& fname_size, const file& desc, pcstr& source_name)
{
#ifdef DEBUG
    if (m_Flags.is(flCacheFiles))
        check_cached_files(fname, fname_size, desc, source_name);
#endif // DEBUG

    file_from_cache_impl(R, fname, desc);
}

void CLocatorAPI::file_from_archive(IReader*& R, pcstr fname, const file& desc)
{
    // Archived one
    archive& A = m_archives[desc.vfs];
    size_t start = desc.ptr / dwAllocGranularity * dwAllocGranularity;
    size_t end = (desc.ptr + desc.size_compressed) / dwAllocGranularity;
    if ((desc.ptr + desc.size_compressed) % dwAllocGranularity)
        end += 1;
    end *= dwAllocGranularity;
    if (end > A.size)
        end = A.size;
    const size_t sz = end - start;
#if defined(XR_PLATFORM_WINDOWS)
    u8* ptr = (u8*)MapViewOfFile(A.hSrcMap, FILE_MAP_READ, 0, start, sz);
    VERIFY3(ptr, "cannot create file mapping on file", fname);
#elif defined(XR_PLATFORM_POSIX)
    u8* ptr = (u8*)::mmap(NULL, sz, PROT_READ, MAP_SHARED, A.hSrcFile, start);
    VERIFY3(ptr && ptr != MAP_FAILED, "cannot create file mapping on file", fname);
#else
#   error Select or add implementation for your platform
#endif

    string1024 temp;
    xr_sprintf(temp, sizeof temp, "%s:%s", A.path.c_str(), fname);

#ifdef FS_DEBUG
    register_file_mapping(ptr, sz, temp);
#endif // DEBUG

    size_t ptr_offs = desc.ptr - start;
    if (desc.size_real == desc.size_compressed)
    {
        R = xr_new<CPackReader>(ptr, ptr + ptr_offs, desc.size_real);
        return;
    }

    // Compressed
    u8* dest = xr_alloc<u8>(desc.size_real);
    rtc_decompress(dest, desc.size_real, ptr + ptr_offs, desc.size_compressed);
    R = xr_new<CTempReader>(dest, desc.size_real, 0);
#if defined(XR_PLATFORM_WINDOWS)
    UnmapViewOfFile(ptr);
#elif defined(XR_PLATFORM_POSIX)
    ::munmap(ptr, sz);
#else
#   error Select or add implementation for your platform
#endif

#ifdef FS_DEBUG
    unregister_file_mapping(ptr, sz);
#endif // DEBUG
}

void CLocatorAPI::file_from_archive(CStreamReader*& R, pcstr fname, const file& desc)
{
    archive& A = m_archives[desc.vfs];
    R_ASSERT2(desc.size_compressed == desc.size_real,
        make_string("cannot use stream reading for compressed data %s, do not compress data to be streamed", fname));

    R = xr_new<CStreamReader>();
#if defined(XR_PLATFORM_WINDOWS)
    R->construct(A.hSrcMap, desc.ptr, desc.size_compressed, A.size, BIG_FILE_READER_WINDOW_SIZE);
#elif defined(XR_PLATFORM_POSIX)
    R->construct(A.hSrcFile, desc.ptr, desc.size_compressed, A.size, BIG_FILE_READER_WINDOW_SIZE);
#else
#   error Select or add implementation for your platform
#endif
}

void CLocatorAPI::copy_file_to_build(IWriter* W, IReader* r) { W->w(r->pointer(), r->length()); }
void CLocatorAPI::copy_file_to_build(IWriter* W, CStreamReader* r)
{
    const size_t buffer_size = r->length();
    u8* buffer = xr_alloc<u8>(buffer_size);
    r->r(buffer, buffer_size);
    W->w(buffer, buffer_size);
    xr_free(buffer);
    r->seek(0);
}

template <typename T>
void CLocatorAPI::copy_file_to_build(T*& r, pcstr source_name)
{
    string_path cpy_name;
    string_path e_cpy_name;
    FS_Path* P;
    // if (!(source_name==strstr(source_name,(P=get_path("$server_root$"))->m_Path)||
    // source_name==strstr(source_name,(P=get_path("$server_data_root$"))->m_Path)))
    // return;

    string_path fs_root;
    update_path(fs_root, "$fs_root$", "");
    pcstr const position = strstr(source_name, fs_root);
    if (position == source_name)
        update_path(cpy_name, "$build_copy$", source_name + xr_strlen(fs_root));
    else
        update_path(cpy_name, "$build_copy$", source_name);

    IWriter* W = w_open(cpy_name);
    if (!W)
    {
        Log("!Can't build:", source_name);
        return;
    }

    copy_file_to_build(W, r);
    w_close(W);
    set_file_age(cpy_name, get_file_age(source_name));
    if (!m_Flags.is(flEBuildCopy))
        return;

    pcstr ext = strext(cpy_name);
    if (!ext)
        return;

    IReader* R = nullptr;
    if (0 == xr_strcmp(ext, ".dds"))
    {
        P = get_path("$game_textures$");
        update_path(e_cpy_name, "$textures$", source_name + xr_strlen(P->m_Path));
        // tga
        *strext(e_cpy_name) = 0;
        xr_strcat(e_cpy_name, ".tga");
        r_close(R = r_open(e_cpy_name));
        // thm
        *strext(e_cpy_name) = 0;
        xr_strcat(e_cpy_name, ".thm");
        r_close(R = r_open(e_cpy_name));
        return;
    }

    if (0 == xr_strcmp(ext, ".ogg"))
    {
        P = get_path("$game_sounds$");
        update_path(e_cpy_name, "$sounds$", source_name + xr_strlen(P->m_Path));
        // wav
        *strext(e_cpy_name) = 0;
        xr_strcat(e_cpy_name, ".wav");
        r_close(R = r_open(e_cpy_name));
        // thm
        *strext(e_cpy_name) = 0;
        xr_strcat(e_cpy_name, ".thm");
        r_close(R = r_open(e_cpy_name));
        return;
    }

    if (0 == xr_strcmp(ext, ".object"))
    {
        xr_strcpy(e_cpy_name, sizeof e_cpy_name, source_name);
        // object thm
        *strext(e_cpy_name) = 0;
        xr_strcat(e_cpy_name, ".thm");
        R = r_open(e_cpy_name);
        if (R)
            r_close(R);
    }
}

bool CLocatorAPI::collapse_game_data_dots(string_path& name)
{
    // A component "." or ".." anywhere: the cheap test first (check_for_file runs for every open)
    const auto dot_component = [](pcstr text) {
        for (pcstr p = strchr(text, '.'); p; p = strchr(p + 1, '.'))
        {
            const bool starts = p == text || p[-1] == '\\' || p[-1] == '/';
            const pcstr end = p[1] == '.' ? p + 2 : p + 1;
            if (starts && (*end == 0 || *end == '\\' || *end == '/'))
                return true;
        }
        return false;
    };
    if (!dot_component(name))
        return true;
    FS_Path* game_data = nullptr;
    if (!get_path("$game_data$", &game_data) || !game_data)
        return true;
    string_path root, normalized;
    NormalizeIndexName(root, game_data->m_Path);
    NormalizeIndexName(normalized, name);
    const size_t root_length = xr_strlen(root);
    if (0 != strncmp(normalized, root, root_length))
        return true; // not under the game data: as it was

    xr_vector<xr_string> parts;
    bool escapes = false;
    for (pcstr p = normalized + root_length; *p && !escapes;)
    {
        pcstr end = strchr(p, _DELIMITER);
        const xr_string part = end ? xr_string(p, end) : xr_string(p);
        p = end ? end + 1 : p + part.size();
        if (part.empty() || part == ".")
            continue;
        if (part != "..")
            parts.push_back(part);
        else if (!parts.empty())
            parts.pop_back();
        else
            escapes = true;
    }
    if (escapes)
    {
        static xr_set<xr_string> reported; // under m_files_lock: check_for_file runs on worker threads too
        ScopeLock files_scope(m_files_lock);
        if (reported.insert(normalized).second)
            Msg("! FS: [%s] leaves the game data through '..', not opened", name);
        return false;
    }
    xr_string result = root;
    for (size_t i = 0; i < parts.size(); ++i)
    {
        if (i)
            result += _DELIMITER;
        result += parts[i];
    }
    const size_t length = xr_strlen(normalized);
    if (!parts.empty() && length && normalized[length - 1] == _DELIMITER)
        result += _DELIMITER; // a folder
    xr_strcpy(name, result.c_str());
    return true;
}

bool CLocatorAPI::check_for_file(pcstr path, pcstr _fname, string_path& fname, const file*& desc)
{
    check_pathes();

    // correct path
    xr_strcpy(fname, _fname);
    xr_fs_strlwr(fname);

    if (path && path[0])
        update_path(fname, path, fname);
    if (!collapse_game_data_dots(fname))
        return false;

    // Search entry
    file desc_f;
    desc_f.name = fname;
    files_it I;
    {
        ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md
        I = m_files.find(desc_f);
    }
    if (I == m_files.end() && lazy_register(fname)) // 50z1: an appdata cache left out of the startup scan
    {
        ScopeLock files_scope(m_files_lock);
        I = m_files.find(desc_f);
    }
    if (I == m_files.end())
    {
        if (!exist(fname, FSType::External))
            return false;
        const file* extFile = RegisterExternal(fname);
        if (!extFile)
            return false;
        desc = extFile;
    }
    else
        desc = &*I;
    ++dwOpenCounter;
    return true;
}

template <typename T>
T* CLocatorAPI::r_open_impl(pcstr path, pcstr _fname)
{
    T* R = nullptr;
    string_path fname;
    const file* desc = nullptr;
    pcstr source_name = &fname[0];

    if (!check_for_file(path, _fname, fname, desc))
        return nullptr;
    physical_name(*desc, fname); // 10-location-packs.md: a file of a layer lies in the folder of the layer

    // OK, analyse
    const u64 io_t0 = xray::perf::Ticks(); // 50z5-extra-diagnostics.md: the read latency of the [io] lines
    if (VFS_STANDARD_FILE == desc->vfs)
        file_from_cache(R, fname, sizeof fname, *desc, source_name);
    else
        file_from_archive(R, fname, *desc);

    if (R)
        xray::startup_detail::NoteFileOpen(desc->size_real); // 50z1: files / MB of the "* [startup]" lines
    if (R)
        xray::perf::IoOpenNote(xray::perf::Ticks() - io_t0, desc->size_real, VFS_STANDARD_FILE != desc->vfs,
            desc->size_compressed != desc->size_real, std::is_same_v<T, CStreamReader>);

#ifdef DEBUG
    if (R && m_Flags.is(flBuildCopy | flReady))
        copy_file_to_build(R, source_name);
#endif // DEBUG

    if (m_Flags.test(flDumpFileActivity))
        _register_open_file(R, fname);

    return (R);
}

CStreamReader* CLocatorAPI::rs_open(pcstr path, pcstr _fname) { return r_open_impl<CStreamReader>(path, _fname); }
IReader* CLocatorAPI::r_open(pcstr path, pcstr _fname) { return r_open_impl<IReader>(path, _fname); }

// plans/addons_api_support/15-merge-implementation.md, 2.1: the version of the name under the layers that cover it
// now (the base for max_layer 0). Opened as r_open_impl opens an entry.
IReader* CLocatorAPI::r_open_under(pcstr path, pcstr _fname, u16 max_layer)
{
    check_pathes();

    // The name as check_for_file spells it. Not lazy_register / RegisterExternal: those files have no layers.
    string_path fname;
    xr_strcpy(fname, _fname);
    xr_fs_strlwr(fname);
    if (path && path[0])
        update_path(fname, path, fname);

    // The entry is copied under the lock: a mount / unmount on another thread replaces the entries and m_layers
    file desc;
    {
        ScopeLock files_scope(m_files_lock);
        file desc_f;
        desc_f.name = fname;
        const files_it I = m_files.find(desc_f);
        if (I == m_files.end())
            return nullptr;
        desc = *I;

        // Down the chain register_under_layers builds: the layer N keeps the entry right under its own one
        while (desc.layer > max_layer)
        {
            if (desc.layer > m_layers.size())
                return nullptr;
            const fs_layer& L = *m_layers[desc.layer - 1];
            const auto covered = L.covered.find(desc.name);
            if (covered == L.covered.end())
                return nullptr; // the layer brought the name (added): nothing lies under it
            if (covered->second.layer >= desc.layer)
            {
                VERIFY3(false, "broken layer chain", desc.name);
                return nullptr;
            }
            desc = covered->second; // its name is the string of the live entry
        }

        // A folder entry: nothing to read
        const size_t length = xr_strlen(desc.name);
        if (!length || desc.name[length - 1] == '\\' || desc.name[length - 1] == '/')
            return nullptr;
        // A file of a layer lies in the folder of the layer; the name of a base entry is the file itself
        if (!physical_name(desc, fname))
            xr_strcpy(fname, desc.name);
    }
    desc.name = nullptr; // the live entry may leave once the lock is released: only fname is used below

    IReader* R = nullptr;
    pcstr source_name = &fname[0];
    const u64 io_t0 = xray::perf::Ticks(); // as r_open_impl: the [io] lines
    if (VFS_STANDARD_FILE == desc.vfs)
        file_from_cache(R, fname, sizeof fname, desc, source_name);
    else
        file_from_archive(R, fname, desc);
    ++dwOpenCounter;

    if (R)
    {
        xray::startup_detail::NoteFileOpen(desc.size_real);
        xray::perf::IoOpenNote(xray::perf::Ticks() - io_t0, desc.size_real, VFS_STANDARD_FILE != desc.vfs,
            desc.size_compressed != desc.size_real, false);
        if (m_Flags.test(flDumpFileActivity)) // r_close unregisters it
            _register_open_file(R, fname);
    }
    return R;
}
void CLocatorAPI::r_close(IReader*& fs)
{
    if (m_Flags.test(flDumpFileActivity))
        _unregister_open_file(fs);

    xr_delete(fs);
}

void CLocatorAPI::r_close(CStreamReader*& fs)
{
    if (m_Flags.test(flDumpFileActivity))
        _unregister_open_file(fs);

    fs->close();
}

bool CLocatorAPI::write_atomic(pcstr path, const void* data, size_t size)
{
    if (!path || !*path || xr_strlen(path) >= sizeof(string_path) || !data || !size || size > UINT32_MAX)
        return false;

    // Resolve the destination once, just as w_open does. Never put the temporary name in the VFS.
    string_path name, physical;
    NormalizeIndexName(name, path);
    if (writable_layer_name(name, physical))
        NormalizeIndexName(name, physical);
    VerifyPath(name);

#if defined(XR_PLATFORM_WINDOWS)
    const auto target = XRay::Utf8::ToWide(name);
    if (target.empty())
        return false;
    static std::atomic<u32> nextId{0};
    std::wstring temp;
    int fd = -1;
    for (unsigned attempt = 0; attempt < 64; ++attempt)
    {
        temp = target + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
            std::to_wstring(nextId.fetch_add(1, std::memory_order_relaxed));
        const auto error = _wsopen_s(&fd, temp.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT,
            _SH_DENYRW, _S_IREAD | _S_IWRITE);
        if (!error)
            break;
        if (error != EEXIST)
            return false;
    }
    if (fd < 0)
        return false;
    FILE* stream = _wfdopen(fd, L"wb");
    if (!stream)
        _close(fd);
    const auto discard = [&] { DeleteFileW(temp.c_str()); };
#else
    string_path target;
    xr_strcpy(target, name);
    convert_path_separators(target);
    std::string temp = std::string(target) + ".tmp.XXXXXX";
    const int fd = ::mkstemp(temp.data());
    if (fd < 0)
        return false;
    FILE* stream = ::fdopen(fd, "wb");
    if (!stream)
        ::close(fd);
    const auto discard = [&] { ::unlink(temp.c_str()); };
#endif

    bool complete = stream && std::fwrite(data, 1, size, stream) == size && std::fflush(stream) == 0 &&
        !std::ferror(stream);
    if (stream && std::fclose(stream) != 0)
        complete = false;

    // Check metadata before replacing the old file. A failed stat must not leave the index stale.
#if defined(XR_PLATFORM_WINDOWS)
    struct _stat64 st{};
    complete = complete && _wstat64(temp.c_str(), &st) == 0;
#else
    struct stat st{};
    complete = complete && ::stat(temp.c_str(), &st) == 0;
#endif
    if (!complete || static_cast<size_t>(st.st_size) != size)
    {
        discard();
        return false;
    }

    // Serialize the rename and registration with other commits to the same VFS name.
    ScopeLock files_scope(m_files_lock);
#if defined(XR_PLATFORM_WINDOWS)
    const DWORD attributes = GetFileAttributesW(target.c_str());
    const bool readOnly = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY);
    if (readOnly && !SetFileAttributesW(target.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY))
    {
        discard();
        return false;
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        const auto error = GetLastError();
        if (readOnly)
            SetFileAttributesW(target.c_str(), attributes);
        Msg("! Cannot replace [%s] (err=%lu)", name, error);
        discard();
        return false;
    }
#else
    if (::rename(temp.c_str(), target) != 0)
    {
        Msg("! Cannot replace [%s] (errno=%d)", name, errno);
        discard();
        return false;
    }
#endif
    string_path virtualName;
    const u16 layer = writable_layer_of(name, virtualName);
    Register(layer ? virtualName : name, VFS_STANDARD_FILE, 0, 0, u32(size), u32(size), u32(st.st_mtime), layer);
    return true;
}

IWriter* CLocatorAPI::w_open(pcstr path, pcstr _fname)
{
    string_path fname;
    xr_strcpy(fname, _fname);
    xr_fs_strlwr(fname); //,".$");

    if (path && path[0])
        update_path(fname, path, fname);
    string_path physical;
    if (writable_layer_name(fname, physical)) // 10-location-packs.md: a file the layers serve
        xr_strcpy(fname, physical);
    CFileWriter* W = xr_new<CFileWriter>(fname, false);
#ifdef _EDITOR
    if (!W->valid())
        xr_delete(W);
#endif
    return W;
}

IWriter* CLocatorAPI::w_open_ex(pcstr path, pcstr _fname)
{
    string_path fname;
    xr_strcpy(fname, _fname);
    xr_fs_strlwr(fname); //,".$");

    if (path && path[0])
        update_path(fname, path, fname);
    string_path physical;
    if (writable_layer_name(fname, physical)) // 10-location-packs.md: a file the layers serve
        xr_strcpy(fname, physical);
    CFileWriter* W = xr_new<CFileWriter>(fname, true);
#ifdef _EDITOR
    if (!W->valid())
        xr_delete(W);
#endif
    return W;
}

bool is_absolute_path(pcstr path)
{
#if defined(XR_PLATFORM_WINDOWS)
    return path[0] && (path[1] == ':' || (path[0] == '\\' && path[1] == '\\'));
#else
    return path[0] == '/';
#endif
}

IWriter* CLocatorAPI::w_open_literal(pcstr _fname)
{
    string_path fname;
    xr_strcpy(fname, _fname);
    xr_fs_strlwr(fname);
    CFileWriter* W = xr_new<CFileWriter>(fname, true);
#ifdef _EDITOR
    if (!W->valid())
        xr_delete(W);
#endif
    return W;
}

void CLocatorAPI::w_close(IWriter*& S)
{
    if (S)
    {
        R_ASSERT(S->fName.size());
        string_path fname;
        xr_strcpy(fname, sizeof fname, S->fName.c_str());
        bool bReg = S->valid();
        xr_delete(S);

        if (bReg)
        {
            // 10-location-packs.md: a file written into a writable layer takes its name in the game data
            string_path virtual_name;
            const u16 layer = writable_layer_of(fname, virtual_name);
            pcstr name = layer ? virtual_name : fname;
#if defined(XR_PLATFORM_WINDOWS)
            struct _stat st{};
            if (_wstat(XRay::Utf8::ToWide(fname).c_str(), &st) == 0)
                Register(name, VFS_STANDARD_FILE, 0, 0, st.st_size, st.st_size, (u32)st.st_mtime, layer);
#elif defined(XR_PLATFORM_POSIX)
            // fName uses FS-index ('\') separators (see restore_path_separators); stat() requires OS separators.
            // Without conversion, stat() fails on POSIX and saves written in-session never enter the VFS index.
            string_path os_name;
            xr_strcpy(os_name, sizeof os_name, fname);
            convert_path_separators(os_name);
            struct stat st{};
            if (::stat(os_name, &st) == 0)
                Register(name, VFS_STANDARD_FILE, 0, 0, st.st_size, st.st_size, (u32)st.st_mtime, layer);
            else
                Msg("! w_close: cannot stat [%s], the file is not in the FS index", os_name);
#else
#   error Select or add implementation for your platform
#endif
        }
    }
}

CLocatorAPI::files_it CLocatorAPI::file_find_it(pcstr fname)
{
    check_pathes();

    file desc_f;
    string_path file_name;
    VERIFY(xr_strlen(fname) * sizeof(char) < sizeof(file_name));
    xr_strcpy(file_name, sizeof file_name, fname);
    desc_f.name = file_name;

    // 40-parallel-prefetch.md: the iterator stays valid after the lock (an insert into the set invalidates none)
    ScopeLock files_scope(m_files_lock);
    return m_files.find(desc_f);
}

bool CLocatorAPI::dir_delete(pcstr initial, pcstr nm, bool remove_files)
{
    string_path fpath;
    if (initial && initial[0])
        update_path(fpath, initial, nm);
    else
        xr_strcpy(fpath, sizeof fpath, nm);
    lazy_scan(fpath, false); // 50z1: it deletes what the index knows

    ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md
    files_set folders;
    files_it I;
    // remove files
    I = file_find_it(fpath);
    if (I != m_files.end())
    {
        size_t base_len = xr_strlen(fpath);
        for (; I != m_files.end();)
        {
            files_it cur_item = I;
            const file& entry = *cur_item;
            I = cur_item;
            ++I;
            if (0 != strncmp(entry.name, fpath, base_len))
                break; // end of list
            if (entry.layer)
                continue; // 10-location-packs.md: the files of a layer are not deleted through the index
            const char* end_symbol = entry.name + xr_strlen(entry.name) - 1;
            if (*end_symbol != _DELIMITER)
            {
                // const char* entry_begin = entry.name+base_len;
                if (!remove_files)
                    return false;
                xr_unlink(entry.name);
                m_files.erase(cur_item);
            }
            else
            {
                folders.insert(entry);
            }
        }
    }
    // remove folders
    files_set::reverse_iterator r_it = folders.rbegin();
    for (; r_it != folders.rend(); ++r_it)
    {
        const char* end_symbol = r_it->name + xr_strlen(r_it->name) - 1;
        if (*end_symbol == _DELIMITER)
        {
#if defined(XR_PLATFORM_WINDOWS)
            _wrmdir(XRay::Utf8::ToWide(r_it->name).c_str());
#else
            rmdir(r_it->name);
#endif
            m_files.erase(*r_it);
        }
    }
    return true;
}

void CLocatorAPI::file_delete(pcstr path, pcstr nm)
{
    string_path fname;
    if (path && path[0])
        update_path(fname, path, nm);
    else
        xr_strcpy(fname, sizeof fname, nm);

    ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md
    const files_it I = file_find_it_lazy(fname); // 50z1
    if (I != m_files.end() && I->layer && m_layers[I->layer - 1]->writable)
    {
        // The player's file of a writable layer (the folder the writes of a location pack go to): it goes from the
        // disk, the name is served again by what lies under it (the file of the pack or of the base)
        layer_file_delete(I);
        return;
    }
    if (I != m_files.end() && I->layer)
    {
        Msg("! FS: [%s] is a file of the layer '%s', not deleted", I->name, layer_id(I->layer));
        return;
    }
    if (I != m_files.end())
    {
        // remove file
#if defined(XR_PLATFORM_WINDOWS)
        _wunlink(XRay::Utf8::ToWide(I->name).c_str());
#elif defined(XR_PLATFORM_POSIX)
        xr_unlink(I->name);
#else
#   error Select or add implementation for your platform
#endif
        auto str = pstr(I->name);
        xr_free(str);
        m_files.erase(I);
    }
}

// A file of a writable layer (I->layer is one, the top entry of the name): deleted on the disk, the entry under it comes
// back (layer_fs covered), or the name leaves the index when the layer brought it. Under m_files_lock
void CLocatorAPI::layer_file_delete(files_it I)
{
    fs_layer& L = *m_layers[I->layer - 1];
    string_path physical;
    if (physical_name(*I, physical))
    {
#if defined(XR_PLATFORM_WINDOWS)
        _wunlink(XRay::Utf8::ToWide(physical).c_str());
#elif defined(XR_PLATFORM_POSIX)
        xr_unlink(physical);
#else
#   error Select or add implementation for your platform
#endif
    }
    const auto covered = L.covered.find(I->name);
    if (covered != L.covered.end())
    {
        // The name string stays the one of the live entry (the covered entry and the key share it)
        const file under = covered->second;
        L.covered.erase(covered);
        const_cast<file&>(*I) = under;
        Msg("* FS: [%s] of the layer '%s' is deleted, the file of %s is served again", I->name, L.id.c_str(),
            under.layer ? layer_id(under.layer) : "the base");
        return;
    }
    Msg("* FS: [%s] of the layer '%s' is deleted", I->name, L.id.c_str());
    L.added.erase(I->name);
    auto str = pstr(I->name);
    m_files.erase(I);
    xr_free(str);
}

void CLocatorAPI::file_copy(pcstr src, pcstr dest)
{
    if (exist(src))
    {
        IReader* S = r_open(src);
        if (S)
        {
            IWriter* D = w_open(dest);
            if (D)
            {
                D->w(S->pointer(), S->length());
                w_close(D);
            }
            r_close(S);
        }
    }
}

void CLocatorAPI::file_rename(pcstr src, pcstr dest, bool overwrite)
{
    ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md
    files_it S = file_find_it_lazy(src); // 50z1
    if (S != m_files.end())
    {
        files_it D = file_find_it_lazy(dest);
        // A file of a writable layer (the player's file of a location pack) as the source, or a name a writable layer
        // serves as the target: a copy (w_open puts it where a write of that name goes) and the delete of the source
        const bool src_writable = S->layer && m_layers[S->layer - 1]->writable;
        const bool dest_writable = D != m_files.end() && D->layer && m_layers[D->layer - 1]->writable;
        if ((src_writable || dest_writable) && !(S->layer && !src_writable))
        {
            if (D != m_files.end() && !overwrite)
                return;
            string_path src_name, dest_name;
            xr_strcpy(src_name, src);
            xr_strcpy(dest_name, dest);
            file_copy(src_name, dest_name); // a file of the writable layer as the target is written over in place
            file_delete(nullptr, src_name);
            return;
        }
        if (S->layer || (D != m_files.end() && D->layer))
        {
            Msg("! FS: [%s] -> [%s]: a file of a layer, not renamed", src, dest); // 10-location-packs.md
            return;
        }
        if (D != m_files.end())
        {
            if (!overwrite)
                return;
#if defined(XR_PLATFORM_WINDOWS)
            _wunlink(XRay::Utf8::ToWide(D->name).c_str());
#elif defined(XR_PLATFORM_POSIX)
            xr_unlink(D->name);
#else
#   error Select or add implementation for your platform
#endif
            auto str = pstr(D->name);
            xr_free(str);
            m_files.erase(D);
        }

        file new_desc = *S;
        // remove existing item
        auto str = pstr(S->name);
        xr_free(str);
        m_files.erase(S);
        // insert updated item
        new_desc.name = xr_fs_strlwr(xr_strdup(dest));
        m_files.insert(new_desc);

        // physically rename file
        VerifyPath(dest);
        pstr conv_dest = xr_strdup(dest);
        convert_path_separators(conv_dest);
#if defined(XR_PLATFORM_WINDOWS)
        _wrename(XRay::Utf8::ToWide(src).c_str(), XRay::Utf8::ToWide(conv_dest).c_str());
#elif defined(XR_PLATFORM_POSIX)
        pstr conv_src = xr_strdup(src);
        convert_path_separators(conv_src);
        if (::rename(conv_src, conv_dest) != 0)
            Msg("! file_rename: cannot rename [%s] to [%s] (errno=%d)", conv_src, conv_dest, errno);
        xr_free(conv_src);
#else
#   error Select or add implementation for your platform
#endif
        xr_free(conv_dest);
    }
}

int CLocatorAPI::file_length(pcstr src)
{
    files_it it = file_find_it_lazy(src); // 50z1 (the stat below does not take a UTF-8 path on Windows)
    if (it != m_files.end())
        return it->size_real;
    struct stat buffer;
    if (stat(src, &buffer) != -1)
        return buffer.st_size;
    return -1;
}

bool CLocatorAPI::path_exist(pcstr path)
{
    return m_paths.find(path) != m_paths.end();
}

FS_Path* CLocatorAPI::append_path(pcstr path_alias, pcstr root, pcstr add, bool recursive)
{
    VERIFY(root /**&&root[0]**/);
    VERIFY(false == path_exist(path_alias));
    FS_Path* P = xr_new<FS_Path>(root, add, nullptr, nullptr, 0);
    bNoRecurse = !recursive;
    Recurse(P->m_Path);
    m_paths.emplace(xr_strdup(path_alias), P);
    return P;
}

FS_Path* CLocatorAPI::get_path(pcstr path)
{
    const auto P = m_paths.find(path);
    R_ASSERT2(P != m_paths.end(), path);
    return P->second;
}

bool CLocatorAPI::get_path(pcstr path, FS_Path** outPath)
{
    const auto P = m_paths.find(path);

    if (P != m_paths.end())
    {
        if (outPath)
            *outPath = P->second;
        return true;
    }

    return false;
}

pcstr CLocatorAPI::update_path(string_path& dest, pcstr initial, pcstr src, bool crashOnNotFound /*= true*/)
{
    FS_Path* path;
    if (!get_path(initial, &path))
    {
        R_ASSERT3(!crashOnNotFound, "Failed to find FS path", initial);
        return nullptr;
    }

    return path->_update(dest, src);
}
/*
void CLocatorAPI::update_path(xr_string& dest, pcstr initial, pcstr src)
{
    return get_path(initial)->_update(dest,src);
}
}*/

u32 CLocatorAPI::get_file_age(pcstr nm)
{
    check_pathes();

    files_it I = file_find_it_lazy(nm); // 50z1
    return I != m_files.end() ? I->modif : u32(-1);
}

void CLocatorAPI::set_file_age(pcstr nm, u32 age)
{
    check_pathes();

    // set file
    _utimbuf tm;
    tm.actime = age;
    tm.modtime = age;
    int res = _utime(nm, &tm);
    if (0 != res)
    {
        string1024 error;
        xr_strerror(errno, error, sizeof(error));
        Msg("! Can't set file age: '%s'. Error: '%s'", nm, error);
    }
    else
    {
        // update record
        files_it I = file_find_it(nm);
        if (I != m_files.end())
        {
            file& F = (file&)*I;
            F.modif = age;
        }
    }
}

void CLocatorAPI::rescan_path(pcstr full_path, bool bRecurse)
{
    ScopeLock files_scope(m_files_lock); // 40-parallel-prefetch.md (Recurse -> Register locks it again: recursive)
    file desc;
    desc.name = full_path;
    files_it I = m_files.lower_bound(desc);
    if (I == m_files.end())
        return;

    size_t base_len = xr_strlen(full_path);
    for (; I != m_files.end();)
    {
        files_it cur_item = I;
        const file& entry = *cur_item;
        I = cur_item;
        ++I;
        if (0 != strncmp(entry.name, full_path, base_len))
            break; // end of list
        // 10-location-packs.md: a layer keeps its entries, the walk below puts the base ones under them (Register)
        if (entry.vfs != VFS_STANDARD_FILE || entry.layer)
            continue;
        pcstr entry_begin = entry.name + base_len;
        if (!bRecurse && strchr(entry_begin, _DELIMITER))
            continue;
        // erase item
        auto str = pstr(cur_item->name);
        xr_free(str);
        m_files.erase(cur_item);
    }
    bNoRecurse = !bRecurse;
    Recurse(full_path);
}

void CLocatorAPI::rescan_pathes()
{
    m_Flags.set(flNeedRescan, false);
    for (const auto& it : m_paths)
    {
        FS_Path* P = it.second;
        if (P->m_Flags.is(FS_Path::flNeedRescan))
        {
            rescan_path(P->m_Path, P->m_Flags.is(FS_Path::flRecurse));
            P->m_Flags.set(FS_Path::flNeedRescan, false);
        }
    }
}

void CLocatorAPI::lock_rescan() { m_iLockRescan++; }
void CLocatorAPI::unlock_rescan()
{
    m_iLockRescan--;
    VERIFY(m_iLockRescan >= 0);
    if (0 == m_iLockRescan && m_Flags.is(flNeedRescan))
        rescan_pathes();
}

void CLocatorAPI::check_pathes()
{
    if (m_Flags.is(flNeedRescan) && 0 == m_iLockRescan)
    {
        lock_rescan();
        rescan_pathes();
        unlock_rescan();
    }
}

bool CLocatorAPI::can_write_to_folder(pcstr path)
{
    if (path && path[0])
    {
        string_path temp;
        pcstr fn = "$!#%TEMP%#!$.$$$";
        strconcat(sizeof temp, temp, path, path[xr_strlen(path) - 1] != _DELIMITER ? DELIMITER : "", fn);
#if defined(XR_PLATFORM_WINDOWS)
        const std::wstring wtemp = XRay::Utf8::ToWide(temp);
        FILE* hf = _wfopen(wtemp.c_str(), L"wb");
#else
        FILE* hf = fopen(temp, "wb");
#endif
        if (hf == nullptr)
            return false;
        fclose(hf);
        xr_unlink(temp);
        return true;
    }
    return false;
}

bool CLocatorAPI::can_write_to_alias(pcstr path)
{
    string_path temp;
    update_path(temp, path, "");
    return can_write_to_folder(temp);
}

bool CLocatorAPI::can_modify_file(pcstr fname)
{
#if defined(XR_PLATFORM_WINDOWS)
    const std::wstring wfname = XRay::Utf8::ToWide(fname);
    FILE* hf = _wfopen(wfname.c_str(), L"r+b");
#else
    FILE* hf = fopen(fname, "r+b");
#endif
    if (hf)
    {
        fclose(hf);
        return true;
    }
    else
    {
        return false;
    }
}

bool CLocatorAPI::can_modify_file(pcstr path, pcstr name)
{
    string_path temp;
    update_path(temp, path, name);
    return can_modify_file(temp);
}

CLocatorAPI::archive_file_header::archive_file_header(IReader& reader)
{
    size = reader.r_u16();
    size_real = reader.r_u32();
    size_compr = reader.r_u32();
    crc = reader.r_u32();

    const size_t name_length = size - ELEMENTS_SIZE;
    VERIFY(name_length < sizeof(name));

    reader.r(&name, name_length);
    name[name_length] = 0;

    ptr = reader.r_u32();
}

CLocatorAPI::archive_file_header::archive_file_header(IWriter& writer,
    pcstr file_name, u32 real_size, u32 compressed_size, u32 crc_sum, u32 pointer
)
    : size_real(real_size),
      size_compr(compressed_size),
      crc(crc_sum),
      ptr(pointer)
{
    const size_t file_name_size = (xr_strlen(file_name) + 0) * sizeof(char);
    const size_t buffer_size = file_name_size + ELEMENTS_SIZE;
    VERIFY(buffer_size <= size_t(u16(-1)));
    size = u16(buffer_size);

    writer.w_u16(size);
    writer.w_u32(size_real);
    writer.w_u32(size_compr);
    writer.w_u32(crc);

    writer.w(file_name, file_name_size);
    xr_strcpy(name, file_name);

    writer.w_u32(ptr);
}
