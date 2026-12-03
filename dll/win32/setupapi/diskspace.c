/*
 * SetupAPI DiskSpace functions
 *
 * Copyright 2004 CodeWeavers (Aric Stewart)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "setupapi_private.h"

/*
 * A disk space list is the list of files an installation would copy or
 * delete, each with the space it needs (the copied size minus the size of
 * the file it replaces, unless SPDSL_IGNORE_DISK). The space required on a
 * drive is the sum over the files on that drive.
 */
struct file
{
    WCHAR *path;
    LONGLONG size;
    UINT op;
};

struct disk_space_list
{
    UINT flags;
    struct file *files;
    SIZE_T count, capacity;
};

static BOOL ascii_isalpha(WCHAR c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static WCHAR ascii_tolower(WCHAR c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

/* Space is allocated by 4 KB clusters */
static LONGLONG get_aligned_size(LONGLONG size)
{
    return (size + 4095) & ~(LONGLONG)4095;
}

static WCHAR *strdupAtoW_diskspace(const char *str)
{
    WCHAR *ret;
    DWORD len;

    if (!str) return NULL;
    len = MultiByteToWideChar(CP_ACP, 0, str, -1, NULL, 0);
    if ((ret = HeapAlloc(GetProcessHeap(), 0, len * sizeof(WCHAR))))
        MultiByteToWideChar(CP_ACP, 0, str, -1, ret, len);
    return ret;
}

/***********************************************************************
 *      SetupCreateDiskSpaceListW  (SETUPAPI.@)
 */
HDSKSPC WINAPI SetupCreateDiskSpaceListW(PVOID Reserved1, DWORD Reserved2, UINT Flags)
{
    struct disk_space_list *list;

    TRACE("(%p, %u, 0x%08x)\n", Reserved1, Reserved2, Flags);

    if (Reserved1 || Reserved2 || Flags & ~SPDSL_IGNORE_DISK)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }

    if (!(list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*list))))
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    list->flags = Flags;
    return list;
}


/***********************************************************************
 *		SetupCreateDiskSpaceListA  (SETUPAPI.@)
 */
HDSKSPC WINAPI SetupCreateDiskSpaceListA(PVOID Reserved1, DWORD Reserved2, UINT Flags)
{
    return SetupCreateDiskSpaceListW( Reserved1, Reserved2, Flags );
}

/***********************************************************************
 *		SetupDuplicateDiskSpaceListW  (SETUPAPI.@)
 */
HDSKSPC WINAPI SetupDuplicateDiskSpaceListW(HDSKSPC DiskSpace, PVOID Reserved1, DWORD Reserved2, UINT Flags)
{
    struct disk_space_list *copy, *list = DiskSpace;
    SIZE_T i;

    if (Reserved1 || Reserved2 || Flags)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }

    if (!DiskSpace)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return NULL;
    }

    if (!(copy = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*copy))))
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    copy->flags = list->flags;

    if (list->count)
    {
        if (!(copy->files = HeapAlloc(GetProcessHeap(), 0, list->count * sizeof(*copy->files))))
        {
            HeapFree(GetProcessHeap(), 0, copy);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        copy->capacity = list->count;
        for (i = 0; i < list->count; ++i)
        {
            SIZE_T len = (lstrlenW(list->files[i].path) + 1) * sizeof(WCHAR);

            if (!(copy->files[i].path = HeapAlloc(GetProcessHeap(), 0, len)))
            {
                SetupDestroyDiskSpaceList(copy);
                SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                return NULL;
            }
            memcpy(copy->files[i].path, list->files[i].path, len);
            copy->files[i].op = list->files[i].op;
            copy->files[i].size = list->files[i].size;
            copy->count++;
        }
    }

    return copy;
}

/***********************************************************************
 *		SetupDuplicateDiskSpaceListA  (SETUPAPI.@)
 */
HDSKSPC WINAPI SetupDuplicateDiskSpaceListA(HDSKSPC DiskSpace, PVOID Reserved1, DWORD Reserved2, UINT Flags)
{
    return SetupDuplicateDiskSpaceListW(DiskSpace, Reserved1, Reserved2, Flags);
}

/***********************************************************************
*		SetupQuerySpaceRequiredOnDriveW  (SETUPAPI.@)
*/
BOOL WINAPI SetupQuerySpaceRequiredOnDriveW(HDSKSPC DiskSpace,
                        LPCWSTR DriveSpec, LONGLONG *SpaceRequired,
                        PVOID Reserved1, UINT Reserved2)
{
    struct disk_space_list *list = DiskSpace;
    BOOL has_files = FALSE;
    LONGLONG size = 0;
    SIZE_T i;

    TRACE("(%p, %s, %p, %p, %u)\n", DiskSpace, debugstr_w(DriveSpec), SpaceRequired, Reserved1, Reserved2);

    if (!DiskSpace)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    if (!DriveSpec)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!ascii_isalpha(DriveSpec[0]) || DriveSpec[1] != ':' || DriveSpec[2])
    {
        SetLastError(ERROR_INVALID_DRIVE);
        return FALSE;
    }

    for (i = 0; i < list->count; ++i)
    {
        if (ascii_tolower(DriveSpec[0]) == ascii_tolower(list->files[i].path[0]))
        {
            has_files = TRUE;
            size += list->files[i].size;
        }
    }

    if (!has_files)
    {
        SetLastError(ERROR_INVALID_DRIVE);
        return FALSE;
    }

    *SpaceRequired = size;
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/***********************************************************************
*		SetupQuerySpaceRequiredOnDriveA  (SETUPAPI.@)
*/
BOOL WINAPI SetupQuerySpaceRequiredOnDriveA(HDSKSPC DiskSpace,
                        LPCSTR DriveSpec, LONGLONG *SpaceRequired,
                        PVOID Reserved1, UINT Reserved2)
{
    LPWSTR DriveSpecW;
    BOOL ret;

    /* The parameter validation checks are in a different order from the
     * Unicode variant of SetupQuerySpaceRequiredOnDrive. */
    if (!DriveSpec)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!DiskSpace)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    if (!(DriveSpecW = strdupAtoW_diskspace(DriveSpec)))
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }

    ret = SetupQuerySpaceRequiredOnDriveW(DiskSpace, DriveSpecW, SpaceRequired,
                                          Reserved1, Reserved2);

    HeapFree(GetProcessHeap(), 0, DriveSpecW);

    return ret;
}

/***********************************************************************
*		SetupDestroyDiskSpaceList  (SETUPAPI.@)
*/
BOOL WINAPI SetupDestroyDiskSpaceList(HDSKSPC DiskSpace)
{
    struct disk_space_list *list = DiskSpace;
    SIZE_T i;

    if (!list)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    for (i = 0; i < list->count; ++i)
        HeapFree(GetProcessHeap(), 0, list->files[i].path);
    HeapFree(GetProcessHeap(), 0, list->files);
    HeapFree(GetProcessHeap(), 0, list);
    return TRUE;
}

/***********************************************************************
*		SetupAddToDiskSpaceListW  (SETUPAPI.@)
*/
BOOL WINAPI SetupAddToDiskSpaceListW(HDSKSPC diskspace, PCWSTR targetfile,
                                    LONGLONG filesize, UINT operation,
                                    PVOID reserved1, UINT reserved2)
{
    struct disk_space_list *list = diskspace;
    WIN32_FILE_ATTRIBUTE_DATA attr;
    WCHAR *full_path;
    LONGLONG size;
    DWORD len;
    SIZE_T i;

    TRACE("(%p, %s, %I64d, %u, %p, %u)\n", diskspace, debugstr_w(targetfile),
          filesize, operation, reserved1, reserved2);

    if (!list)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    if (operation != FILEOP_COPY && operation != FILEOP_DELETE)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!targetfile || !(len = GetFullPathNameW(targetfile, 0, NULL, NULL)))
    {
        SetLastError(ERROR_INVALID_NAME);
        return FALSE;
    }
    if (!(full_path = HeapAlloc(GetProcessHeap(), 0, len * sizeof(WCHAR))))
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    GetFullPathNameW(targetfile, len, full_path, NULL);

    if (!ascii_isalpha(full_path[0]) || full_path[1] != ':' || full_path[lstrlenW(full_path) - 1] == '\\')
    {
        HeapFree(GetProcessHeap(), 0, full_path);
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    /* A deleted file frees space, a copied one replaces the existing file */
    size = (operation == FILEOP_DELETE) ? 0 : get_aligned_size(filesize);
    if (!(list->flags & SPDSL_IGNORE_DISK) &&
        GetFileAttributesExW(full_path, GetFileExInfoStandard, &attr) &&
        !(attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        size -= get_aligned_size(((LONGLONG)attr.nFileSizeHigh << 32) | attr.nFileSizeLow);
    }

    for (i = 0; i < list->count; ++i)
    {
        if (!lstrcmpiW(full_path, list->files[i].path))
        {
            /* Deleting a file the list copies does not cancel the copy */
            if (!(operation == FILEOP_DELETE && list->files[i].op == FILEOP_COPY))
            {
                list->files[i].op = operation;
                list->files[i].size = size;
            }
            HeapFree(GetProcessHeap(), 0, full_path);
            SetLastError(ERROR_SUCCESS);
            return TRUE;
        }
    }

    if (list->count == list->capacity)
    {
        SIZE_T capacity = max(list->capacity * 2, 16);
        struct file *files;

        if (list->files)
            files = HeapReAlloc(GetProcessHeap(), 0, list->files, capacity * sizeof(*files));
        else
            files = HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*files));
        if (!files)
        {
            HeapFree(GetProcessHeap(), 0, full_path);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        list->files = files;
        list->capacity = capacity;
    }

    list->files[list->count].path = full_path;
    list->files[list->count].op = operation;
    list->files[list->count].size = size;
    ++list->count;
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/***********************************************************************
*		SetupAddToDiskSpaceListA  (SETUPAPI.@)
*/
BOOL WINAPI SetupAddToDiskSpaceListA(HDSKSPC diskspace, PCSTR targetfile,
                                    LONGLONG filesize, UINT operation,
                                    PVOID reserved1, UINT reserved2)
{
    WCHAR *targetfileW = NULL;
    BOOL ret;

    if (targetfile && !(targetfileW = strdupAtoW_diskspace(targetfile)))
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }

    ret = SetupAddToDiskSpaceListW(diskspace, targetfileW, filesize, operation, reserved1, reserved2);
    HeapFree(GetProcessHeap(), 0, targetfileW);
    return ret;
}

/***********************************************************************
*		SetupQueryDrivesInDiskSpaceListW  (SETUPAPI.@)
*
* The drives are returned as a list of lower case "x:" strings, ended by an
* empty string. When the buffer is too small, the size reported is the one
* needed up to the first drive that did not fit.
*/
BOOL WINAPI SetupQueryDrivesInDiskSpaceListW(HDSKSPC diskspace, PWSTR buffer,
                                             DWORD buffer_size, PDWORD required_size)
{
    struct disk_space_list *list = diskspace;
    BOOL drives[26] = { FALSE };
    DWORD size = 0;
    SIZE_T i;
    int drive;

    TRACE("(%p, %p, %u, %p)\n", diskspace, buffer, buffer_size, required_size);

    if (!list)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    for (i = 0; i < list->count; ++i)
        drives[ascii_tolower(list->files[i].path[0]) - 'a'] = TRUE;

    for (drive = 0; drive < 26; ++drive)
    {
        if (!drives[drive])
            continue;

        size += 3;
        if (buffer)
        {
            if (size + 1 > buffer_size)
            {
                if (required_size) *required_size = size + 1;
                SetLastError(ERROR_INSUFFICIENT_BUFFER);
                return FALSE;
            }
            buffer[size - 3] = 'a' + drive;
            buffer[size - 2] = ':';
            buffer[size - 1] = 0;
        }
    }

    if (buffer)
    {
        if (size + 1 > buffer_size)
        {
            if (required_size) *required_size = size + 1;
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        buffer[size] = 0;
    }

    if (required_size) *required_size = size + 1;
    return TRUE;
}

/***********************************************************************
*		SetupQueryDrivesInDiskSpaceListA  (SETUPAPI.@)
*/
BOOL WINAPI SetupQueryDrivesInDiskSpaceListA(HDSKSPC diskspace, PSTR buffer,
                                             DWORD buffer_size, PDWORD required_size)
{
    WCHAR *bufferW = NULL;
    DWORD size;
    BOOL ret;

    if (buffer)
    {
        if (!(bufferW = HeapAlloc(GetProcessHeap(), 0, max(buffer_size, 1) * sizeof(WCHAR))))
        {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
    }

    /* The drive list is plain ASCII: one character per character */
    ret = SetupQueryDrivesInDiskSpaceListW(diskspace, bufferW, buffer_size, &size);
    if (ret && buffer)
    {
        DWORD i;

        for (i = 0; i < size; ++i)
            buffer[i] = (char)bufferW[i];
    }
    if (required_size) *required_size = size;

    HeapFree(GetProcessHeap(), 0, bufferW);
    return ret;
}

/* Add the files of a CopyFiles or DelFiles section */
/* The SourceDisksFiles line of a file, from the platform section first */
static BOOL find_source_file(HINF inf, const WCHAR *name, INFCONTEXT *context)
{
    WCHAR section[MAX_INF_STRING_LENGTH];

    if (SetupDiGetActualSectionToInstallW(inf, L"SourceDisksFiles", section, ARRAYSIZE(section), NULL, NULL) &&
        SetupFindFirstLineW(inf, section, name, context))
        return TRUE;

    return SetupFindFirstLineW(inf, L"SourceDisksFiles", name, context);
}

static BOOL add_section_to_list(struct disk_space_list *list, HINF inf, HINF layout,
                                const WCHAR *section, UINT operation)
{
    INFCONTEXT line, source;
    WCHAR dest_dir[MAX_PATH], dest_name[MAX_PATH], src_name[MAX_PATH], *path;
    INT size;
    BOOL ret;

    if (!SetupFindFirstLineW(inf, section, NULL, &line))
    {
        SetLastError(ERROR_SECTION_NOT_FOUND);
        return FALSE;
    }

    if (!SetupGetTargetPathW(inf, NULL, section, dest_dir, ARRAYSIZE(dest_dir), NULL))
        return FALSE;

    do
    {
        if (!SetupGetStringFieldW(&line, 1, dest_name, ARRAYSIZE(dest_name), NULL))
            return FALSE;
        if (!SetupGetStringFieldW(&line, 2, src_name, ARRAYSIZE(src_name), NULL) || !src_name[0])
            lstrcpyW(src_name, dest_name);

        /* The size comes from the SourceDisksFiles line of the source file */
        if (!find_source_file(layout ? layout : inf, src_name, &source))
        {
            SetLastError(ERROR_LINE_NOT_FOUND);
            return FALSE;
        }
        if (!SetupGetIntField(&source, 3, &size))
            size = 0;

        path = HeapAlloc(GetProcessHeap(), 0, (lstrlenW(dest_dir) + lstrlenW(dest_name) + 2) * sizeof(WCHAR));
        if (!path)
        {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        lstrcpyW(path, dest_dir);
        if (path[0] && path[lstrlenW(path) - 1] != '\\')
            lstrcatW(path, L"\\");
        lstrcatW(path, dest_name);

        ret = SetupAddToDiskSpaceListW(list, path, size, operation, NULL, 0);
        HeapFree(GetProcessHeap(), 0, path);
        if (!ret)
            return FALSE;
    }
    while (SetupFindNextLine(&line, &line));

    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/***********************************************************************
*		SetupAddSectionToDiskSpaceListW  (SETUPAPI.@)
*/
BOOL WINAPI SetupAddSectionToDiskSpaceListW(HDSKSPC diskspace, HINF hinf, HINF hlist,
                                            PCWSTR section, UINT operation,
                                            PVOID reserved1, UINT reserved2)
{
    TRACE("(%p, %p, %p, %s, %u, %p, %u)\n", diskspace, hinf, hlist, debugstr_w(section),
          operation, reserved1, reserved2);

    if (!diskspace)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    if (!hinf || !section)
    {
        SetLastError(ERROR_SECTION_NOT_FOUND);
        return FALSE;
    }

    if (operation != FILEOP_COPY && operation != FILEOP_DELETE)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    return add_section_to_list(diskspace, hinf, hlist, section, operation);
}

/***********************************************************************
*		SetupAddSectionToDiskSpaceListA  (SETUPAPI.@)
*/
BOOL WINAPI SetupAddSectionToDiskSpaceListA(HDSKSPC diskspace, HINF hinf, HINF hlist,
                                            PCSTR section, UINT operation,
                                            PVOID reserved1, UINT reserved2)
{
    WCHAR *sectionW = NULL;
    BOOL ret;

    if (section && !(sectionW = strdupAtoW_diskspace(section)))
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }

    ret = SetupAddSectionToDiskSpaceListW(diskspace, hinf, hlist, sectionW, operation, reserved1, reserved2);
    HeapFree(GetProcessHeap(), 0, sectionW);
    return ret;
}

/* Add every section a CopyFiles= or DelFiles= directive of the install section names */
static BOOL add_install_directive(struct disk_space_list *list, HINF inf, HINF layout,
                                  const WCHAR *install, const WCHAR *directive, UINT operation)
{
    INFCONTEXT line;
    WCHAR section[MAX_INF_STRING_LENGTH];
    DWORD field, count;

    if (!SetupFindFirstLineW(inf, install, directive, &line))
        return TRUE;

    do
    {
        count = SetupGetFieldCount(&line);
        for (field = 1; field <= count; ++field)
        {
            if (!SetupGetStringFieldW(&line, field, section, ARRAYSIZE(section), NULL) || !section[0])
                continue;
            /* "@file" is a single file, not a section */
            if (section[0] == '@')
                continue;
            /* A directive naming a section the INF does not have is ignored */
            if (!add_section_to_list(list, inf, layout, section, operation) &&
                GetLastError() != ERROR_SECTION_NOT_FOUND)
                return FALSE;
        }
    }
    while (SetupFindNextMatchLineW(&line, directive, &line));

    return TRUE;
}

/***********************************************************************
*		SetupAddInstallSectionToDiskSpaceListW  (SETUPAPI.@)
*/
BOOL WINAPI SetupAddInstallSectionToDiskSpaceListW(HDSKSPC diskspace, HINF hinf, HINF hlist,
                                                   PCWSTR section, PVOID reserved1, UINT reserved2)
{
    TRACE("(%p, %p, %p, %s, %p, %u)\n", diskspace, hinf, hlist, debugstr_w(section),
          reserved1, reserved2);

    if (!diskspace)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    if (!hinf)
        return TRUE;

    if (!section)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!add_install_directive(diskspace, hinf, hlist, section, L"CopyFiles", FILEOP_COPY) ||
        !add_install_directive(diskspace, hinf, hlist, section, L"DelFiles", FILEOP_DELETE))
        return FALSE;

    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/***********************************************************************
*		SetupAddInstallSectionToDiskSpaceListA  (SETUPAPI.@)
*/
BOOL WINAPI SetupAddInstallSectionToDiskSpaceListA(HDSKSPC diskspace, HINF hinf, HINF hlist,
                                                   PCSTR section, PVOID reserved1, UINT reserved2)
{
    WCHAR *sectionW = NULL;
    BOOL ret;

    if (section && !(sectionW = strdupAtoW_diskspace(section)))
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }

    ret = SetupAddInstallSectionToDiskSpaceListW(diskspace, hinf, hlist, sectionW, reserved1, reserved2);
    HeapFree(GetProcessHeap(), 0, sectionW);
    return ret;
}
