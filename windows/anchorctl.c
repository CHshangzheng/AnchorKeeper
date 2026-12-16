/*
 * anchorctl.exe — AnchorCore 用户态控制/查询工具
 * 用法: anchorctl stats [outfile_utf8]
 *   打开 \\.\AnchorCore，发 IOCTL 取统计，把数字打到屏幕；
 *   若给出 outfile，则把"最近看到的完整路径"以 UTF-8 写入该文件。
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define ANC_IOCTL_GET_STATS  0x00222000UL   /* CTL_CODE(FILE_DEVICE_UNKNOWN,0x800,METHOD_BUFFERED,FILE_ANY_ACCESS) */
#define ANC_STATS_MAGIC      0x414E4332UL

typedef struct _ANC_STATS {
    ULONG  Magic;
    ULONG  Version;
    ULONG  SetInfoCount;
    ULONG  CreateCount;
    ULONG  DenyCount;
    ULONG  DeleteDeny;
    ULONG  DocDeny;
    ULONG  NameQueryFail;
    ULONG  PathMode;
    ULONG  LastNameLen;
    WCHAR  LastName[260];
} ANC_STATS;

int main(int argc, char **argv)
{
    HANDLE h;
    ANC_STATS st;
    DWORD ret = 0;
    int i;
    char outpath[512];
    int have_out = 0;

    memset(&st, 0, sizeof(st));

    if (argc >= 3 && _stricmp(argv[1], "stats") == 0) {
        strncpy(outpath, argv[2], sizeof(outpath) - 1);
        outpath[sizeof(outpath) - 1] = 0;
        have_out = 1;
    }

    h = CreateFileW(L"\\\\.\\AnchorCore", GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("open \\\\.\\AnchorCore failed err=%lu\n", GetLastError());
        return 1;
    }

    if (!DeviceIoControl(h, ANC_IOCTL_GET_STATS, NULL, 0, &st, sizeof(st), &ret, NULL)) {
        printf("ioctl failed err=%lu\n", GetLastError());
        CloseHandle(h);
        return 2;
    }
    CloseHandle(h);

    printf("magic=0x%08lX version=0x%08lX\n", (unsigned long)st.Magic, (unsigned long)st.Version);
    printf("setinfo=%lu create=%lu deny=%lu delete=%lu docdeny=%lu qfail=%lu pathmode=%lu lastlen=%lu\n",
           (unsigned long)st.SetInfoCount, (unsigned long)st.CreateCount,
           (unsigned long)st.DenyCount, (unsigned long)st.DeleteDeny,
           (unsigned long)st.DocDeny, (unsigned long)st.NameQueryFail,
           (unsigned long)st.PathMode, (unsigned long)st.LastNameLen);

    if (have_out) {
        FILE *f = fopen(outpath, "wb");
        if (f) {
            char utf8[2048];
            int n = 0;
            int wlen = (int)(st.LastNameLen / sizeof(WCHAR));
            if (wlen > 259) wlen = 259;
            if (wlen > 0) {
                n = WideCharToMultiByte(CP_UTF8, 0, st.LastName, wlen, utf8, sizeof(utf8) - 1, NULL, NULL);
                if (n < 0) n = 0;
            }
            utf8[n] = 0;
            fwrite("\xEF\xBB\xBF", 1, 3, f);
            fprintf(f, "last=%s\n", utf8);
            fprintf(f, "deny=%lu\n", (unsigned long)st.DenyCount);
            fclose(f);
            printf("wrote %s\n", outpath);
        } else {
            printf("cannot write %s\n", outpath);
        }
    }

    /* 不论是否写了文件，最后校验魔数，防止结构错位 */
    if (st.Magic != ANC_STATS_MAGIC) {
        printf("MAGIC MISMATCH\n");
        return 3;
    }
    return 0;
}