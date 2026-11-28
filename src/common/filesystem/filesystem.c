/**********************************************************************************************
*
FILESYSTEM UTILITY MODULE (implementation)
*
Implements the custom file IO helpers declared in filesystem/filesystem.h using standard C stdio
(file-text reading) and POSIX dirent.h (directory enumeration). Owned heap buffers are allocated
and released through the project memory wrappers (AllocateBytes / ReallocateBytes / Deallocate),
so every allocation stays inside the existing byte-tracking system. The free paths pass 0 for the
Deallocate byte count: cmemory frees the block and NULLs the pointer regardless of the count
(which only feeds diagnostic counters), and the public free signatures do not carry a size.
*
**********************************************************************************************/
#include "filesystem/filesystem.h"

#include <stdio.h>  // fopen / fseek / ftell / fread / fclose / snprintf
#include <string.h> // strlen / strrchr
#include <dirent.h> // opendir / readdir / closedir
#include <sys/stat.h> // stat / mkdir

#ifdef _WIN32
#include <direct.h>  // _mkdir
#include <io.h>      // _commit / _fileno
#include <windows.h> // ReplaceFileA / MoveFileExA
#else
#include <unistd.h>  // fsync / fileno
#endif

// Chunk size for the POSIX backup copy.
#define FS_COPY_CHUNK_BYTES 4096

#include "memory/cmemory.h" // AllocateBytes / ReallocateBytes / Deallocate

// ============================================================================
// File-text reader
// ============================================================================

// Read an entire text file into a freshly allocated, NUL-terminated heap buffer. Opens in binary
// mode so the ftell size matches the fread byte count exactly (no CRLF translation on Windows).
// Returns NULL on any failure. The reader deliberately does not log: callers attach context.
// OWNERSHIP: caller owns the returned buffer and must release it with FS_FreeFileText().
char *FS_ReadFileText(const char *path)
{
    // Guard: a NULL path has nothing to read.
    if (!path)
    {
        return NULL;
    }

    // Open in binary mode so the byte count from ftell matches fread on Windows.
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        return NULL;
    }

    // Size the file by seeking to the end and reading the offset, then rewind.
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return NULL;
    }
    long len = ftell(f);
    if (len < 0)
    {
        fclose(f);
        return NULL;
    }
    fseek(f, 0, SEEK_SET);

    // Allocate length + 1 so there is always room for the terminating '\0', even for an empty
    // file (AllocateBytes zero-initialises and never returns NULL for a >= 1 byte request).
    char *buffer = (char *)AllocateBytes((size_t)len + 1);

    // Read the whole file; a short read is treated as failure so callers never see partial data.
    size_t read = fread(buffer, 1, (size_t)len, f);
    if (read != (size_t)len)
    {
        Deallocate((void **)&buffer, 0);
        fclose(f);
        return NULL;
    }

    // NUL-terminate so the buffer is safe to hand straight to cJSON_Parse.
    buffer[len] = '\0';

    fclose(f);
    return buffer;
}

// Release a buffer returned by FS_ReadFileText. Safe to call with NULL (Deallocate tolerates it).
// OWNERSHIP: transfers the buffer back to the allocator and clears the caller's reference.
void FS_FreeFileText(char *text)
{
    // Byte count is 0: cmemory frees and NULLs regardless; the public signature carries no size.
    Deallocate((void **)&text, 0);
}

// ============================================================================
// File-text writer, directory creation and atomic replace
// ============================================================================

// Write `text` to `path` in binary mode (no newline translation), replacing any existing file. Returns false
// when the file cannot be opened, written in full, or closed cleanly.
bool FS_WriteFileText(const char *path, const char *text)
{
    if (!path || !text)
    {
        return false;
    }

    FILE *f = fopen(path, "wb");
    if (!f)
    {
        return false;
    }

    size_t length = strlen(text);
    bool ok = fwrite(text, 1, length, f) == length;
    // fclose flushes buffered data, so its result must be checked too.
    if (fclose(f) != 0)
    {
        ok = false;
    }
    return ok;
}

// True when `path` names an existing file or directory.
bool FS_FileExists(const char *path)
{
    struct stat info;
    return path && stat(path, &info) == 0;
}

// Last-modified time of `path` (seconds since the epoch, from stat). False when the path cannot be read.
bool FS_FileModifiedTime(const char *path, long long *out_time)
{
    struct stat info;
    if (!path || !out_time || stat(path, &info) != 0)
    {
        return false;
    }
    *out_time = (long long)info.st_mtime;
    return true;
}

// Create a single directory level. Returns true when it already exists or was created.
bool FS_MakeDirectory(const char *path)
{
    if (!path || path[0] == '\0')
    {
        return false;
    }
    if (FS_FileExists(path))
    {
        return true;
    }
#ifdef _WIN32
    return _mkdir(path) == 0;
#else
    return mkdir(path, 0777) == 0;
#endif
}

// Flush a stdio stream all the way to the storage device: fflush drains the C buffer into the OS, then the
// platform call (_commit on Windows, fsync elsewhere) forces the OS cache onto the disk. Without this a power
// loss or crash right after the replace could leave a renamed-but-empty file. False if either step fails.
bool FS_FlushToDisk(FILE *file)
{
    if (!file || fflush(file) != 0)
    {
        return false;
    }
#ifdef _WIN32
    return _commit(_fileno(file)) == 0;
#else
    return fsync(fileno(file)) == 0;
#endif
}

#ifndef _WIN32
// Copy `from` to `to` (binary, replacing `to`) and flush the copy to disk. POSIX only: Windows keeps its backup
// through ReplaceFileA. Returns false on any read, write or flush error (a partial `to` is removed).
static bool FS_CopyFile(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (!in)
    {
        return false;
    }
    FILE *out = fopen(to, "wb");
    if (!out)
    {
        fclose(in);
        return false;
    }

    // Stream in fixed-size chunks so large saves need no heap buffer.
    char chunk[FS_COPY_CHUNK_BYTES];
    bool ok = true;
    size_t got;
    while (ok && (got = fread(chunk, 1, sizeof chunk, in)) > 0)
    {
        ok = fwrite(chunk, 1, got, out) == got;
    }
    ok = ok && !ferror(in) && FS_FlushToDisk(out);
    fclose(in);
    if (fclose(out) != 0)
    {
        ok = false;
    }
    if (!ok)
    {
        remove(to);
    }
    return ok;
}
#endif

// Replace `final_path` with `tmp_path` so that a failure at any point leaves the previous final file intact.
// The previous final is kept as "<final_path>.bak". Per platform:
//   Windows, final exists:   ReplaceFileA (one atomic call that also writes the backup).
//   Windows, first save:     MoveFileExA with REPLACE_EXISTING | WRITE_THROUGH (atomic, flushed on return).
//   Elsewhere:               copy the old final to .bak, then rename() the temp over the final (POSIX rename is
//                            atomic and replaces the target in one step).
// The caller must already have flushed `tmp_path` (FS_FlushToDisk). The temp file is NOT deleted here on failure.
bool FS_ReplaceFile(const char *tmp_path, const char *final_path)
{
    if (!tmp_path || !final_path)
    {
        return false;
    }

    char backup_path[512];
    int written = snprintf(backup_path, sizeof(backup_path), "%s.bak", final_path);
    if (written < 0 || written >= (int)sizeof(backup_path))
    {
        return false;
    }

    bool had_previous = FS_FileExists(final_path);

#ifdef _WIN32
    if (had_previous)
    {
        return ReplaceFileA(final_path, tmp_path, backup_path, 0, NULL, NULL) != 0;
    }
    return MoveFileExA(tmp_path, final_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    // The backup is a copy (not a rename) so the final path is never missing at any instant.
    if (had_previous && !FS_CopyFile(final_path, backup_path))
    {
        return false;
    }
    return rename(tmp_path, final_path) == 0;
#endif
}
// ============================================================================
// Directory enumeration
// ============================================================================

// List files in `dir` whose name ends with `extension` (case-sensitive), non-recursive. Each
// returned path is dir + "/" + name. Returns { NULL, 0 } when the directory cannot be opened or
// contains no match.
// OWNERSHIP: caller owns the result and must release it with FS_FreeFileList().
FS_FileList FS_ListDirectoryFiles(const char *dir, const char *extension)
{
    FS_FileList list = {0};

    // Guard: a NULL directory yields an empty list.
    if (!dir)
    {
        return list;
    }

    // opendir resolves `dir` relative to the runtime working directory, matching raylib's
    // LoadDirectoryFilesEx. A failure to open yields an empty list (zero catalogue iterations).
    DIR *d = opendir(dir);
    if (!d)
    {
        return list;
    }

    // Grow a heap array of owned path strings by doubling from an initial capacity of 8, so the
    // common small directory needs a single allocation and no second pass.
    int capacity = 8;
    char **paths = (char **)AllocateBytes((size_t)capacity * sizeof(char *));
    int count = 0;

    // Only apply an extension filter when a non-empty extension is supplied.
    const size_t ext_len = (extension && extension[0] != '\0') ? strlen(extension) : 0;
    const size_t dir_len = strlen(dir);

    struct dirent *entry;
    while ((entry = readdir(d)) != NULL)
    {
        const char *name = entry->d_name;

        // Skip the current- and parent-directory entries.
        if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
        {
            continue;
        }

        // Case-sensitive suffix match against the requested extension (name-based, like raylib).
        if (ext_len > 0)
        {
            const size_t name_len = strlen(name);
            if (name_len < ext_len || strcmp(name + (name_len - ext_len), extension) != 0)
            {
                continue;
            }
        }

        // Build the full path as dir + "/" + name into an exactly-sized heap buffer.
        const size_t name_len = strlen(name);
        const size_t path_bytes = dir_len + 1 + name_len + 1; // dir + '/' + name + '\0'
        char *path = (char *)AllocateBytes(path_bytes);
        snprintf(path, path_bytes, "%s/%s", dir, name);

        // Grow the array by doubling when full before pushing the new path.
        if (count == capacity)
        {
            const int new_capacity = capacity * 2;
            paths = (char **)ReallocateBytes(paths,
                                             (size_t)capacity * sizeof(char *),
                                             (size_t)new_capacity * sizeof(char *));
            capacity = new_capacity;
        }

        paths[count] = path;
        count++;
    }

    closedir(d);

    // No matches: release the empty array and return a { NULL, 0 } list.
    if (count == 0)
    {
        Deallocate((void **)&paths, 0);
        return list;
    }

    list.paths = paths;
    list.count = count;
    return list;
}

// Release every path string and the paths array of a list, then zero the struct. Safe on a
// { NULL, 0 } list (the loop does not run and Deallocate tolerates NULL).
// OWNERSHIP: transfers all list storage back to the allocator.
void FS_FreeFileList(FS_FileList *list)
{
    // Guard: nothing to free for a NULL handle.
    if (!list)
    {
        return;
    }

    // Free each owned path string, then the array itself.
    for (int i = 0; i < list->count; i++)
    {
        Deallocate((void **)&list->paths[i], 0);
    }
    Deallocate((void **)&list->paths, 0);

    // Reset the struct so a disposed list reads as empty.
    *list = (FS_FileList){0};
}

// ============================================================================
// Path-stem helper
// ============================================================================

// Write the filename of `path` without its directory and without its extension into `out`,
// NUL-terminated and truncated to out_size. Pure string work into a caller buffer.
// OWNERSHIP: no allocation; the caller owns `out`.
void FS_FileStem(const char *path, char *out, size_t out_size)
{
    // Nothing to write without an output buffer.
    if (out_size == 0)
    {
        return;
    }

    // Default to an empty result; covers NULL/empty path and short-circuits the edge cases.
    out[0] = '\0';
    if (!path || path[0] == '\0')
    {
        return;
    }

    // Find the base name: the character just after the last '/' or '\\' (or the whole string).
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++)
    {
        if (*p == '/' || *p == '\\')
        {
            base = p + 1;
        }
    }

    // An empty base (trailing slash, e.g. "prefabs/") has no stem.
    if (base[0] == '\0')
    {
        return;
    }

    // Find the extension: the last '.' within the base, but only when it is NOT the first
    // character (so a dotfile such as ".config" keeps its whole name).
    const char *dot = NULL;
    for (const char *p = base; *p != '\0'; p++)
    {
        if (*p == '.' && p != base)
        {
            dot = p;
        }
    }

    // Stem length is up to the extension dot, or the whole base when there is no valid extension.
    size_t stem_len = dot ? (size_t)(dot - base) : strlen(base);

    // Truncate to fit the output buffer, leaving room for the terminator.
    if (stem_len > out_size - 1)
    {
        stem_len = out_size - 1;
    }

    memcpy(out, base, stem_len);
    out[stem_len] = '\0';
}
