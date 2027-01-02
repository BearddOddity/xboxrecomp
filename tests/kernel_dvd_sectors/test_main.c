/*
 * RECOMP_DVD_SECTORS: a volume query on the disc drive answers with a DVD's
 * 2048-byte sectors; without the switch with 512, as every volume does.
 *
 * Covers: D: and \Device\CdRom0, with and without the "\??\" prefix and in any
 * case; the cluster stays 16 KB; the data partition is untouched; and a closed
 * handle does not leave its sectors to the next one.
 *
 * Cross-platform: Win32 backend on Windows and Proton, POSIX elsewhere.
 */
#include "kernel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

/* Provided by the generated title; nothing here calls a guest function. */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

static int failures;

/* Opens a directory for a free-space query and checks what the drive answers. */
static void expect(const char *path, unsigned sector)
{
    XBOX_ANSI_STRING name;
    XBOX_OBJECT_ATTRIBUTES oa;
    XBOX_IO_STATUS_BLOCK ios;
    XBOX_FILE_FS_SIZE_INFORMATION info;
    HANDLE h = NULL;
    NTSTATUS st;
    int ok;

    memset(&info, 0, sizeof info);
    name.Length = (USHORT)strlen(path);
    name.MaximumLength = (USHORT)(name.Length + 1);
    name.Buffer = (PCHAR)path;
    oa.RootDirectory = NULL;
    oa.ObjectName = &name;
    oa.Attributes = 0x40;
    st = xbox_NtCreateFile(&h, 0x80100000u /* GENERIC_READ|SYNCHRONIZE */, &oa, &ios,
                           NULL, 0, 3, XBOX_FILE_OPEN, 0x00800021u);
    if (st == 0 && h) {
        st = xbox_NtQueryVolumeInformationFile(h, &ios, &info, sizeof info,
                                               XboxFileFsSizeInformation);
        xbox_NtClose(h);
    }
    ok = st == 0 && info.BytesPerSector == sector
         && info.BytesPerSector * info.SectorsPerAllocationUnit == 0x4000;
    printf("  %-36s %s", path, ok ? "PASS\n" : "FAIL");
    if (!ok) {
        printf(" -- status %08X, %u x %u\n", (unsigned)st, (unsigned)info.BytesPerSector,
               (unsigned)info.SectorsPerAllocationUnit);
        failures++;
    }
}

int main(int argc, char **argv)
{
    unsigned disc = argc > 1 && !strcmp(argv[1], "on") ? 2048u : 512u;
    char root[512];
    int i;

    setvbuf(stdout, NULL, _IONBF, 0);
#if defined(_WIN32)
    {
        char tmp[MAX_PATH];
        unsigned n = 0;
        GetTempPathA(MAX_PATH, tmp);
        do snprintf(root, sizeof root, "%sdvdsectors-%lu-%u", tmp,
                    (unsigned long)GetCurrentProcessId(), n);
        while (!CreateDirectoryA(root, NULL) && ++n < 1000);
        if (n == 1000) return 2;
    }
#else
    strcpy(root, "/tmp/dvdsectorsXXXXXX");
    if (!mkdtemp(root)) return 2;
#endif
    xbox_path_init(root, root);

    expect("D:\\", disc);
    expect("\\??\\D:\\", disc);
    expect("\\??\\d:\\", disc);
    expect("\\Device\\CdRom0\\", disc);
    expect("\\DEVICE\\cdrom0\\", disc);
    expect("\\Device\\Harddisk0\\Partition1\\", 512);
    /* More opens than the table holds: each close gives its place back. */
    for (i = 0; i < 300 && !failures; i++) {
        XBOX_ANSI_STRING name = { 3, 4, (PCHAR)"D:\\" };
        XBOX_OBJECT_ATTRIBUTES oa = { NULL, &name, 0x40 };
        XBOX_IO_STATUS_BLOCK ios;
        HANDLE h = NULL;
        if (xbox_NtCreateFile(&h, 0x80100000u, &oa, &ios, NULL, 0, 3, XBOX_FILE_OPEN,
                              0x00800021u) == 0)
            xbox_NtClose(h);
    }
    expect("D:\\", disc);

    printf("%s\n", failures ? "FAILED" : "OK");
    return failures ? 1 : 0;
}
