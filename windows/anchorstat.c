// anchorstat.c — 查询 AnchorFilter 驱动的挂载/拦截统计
// 用法: anchorstat.exe
// 输出: AttachCount=.. DenyCount=.. ProtectedCount=.. Magic=0x..  (或错误)
#include <windows.h>
#include <stdio.h>

#define IOCTL_ANCHOR_QUERY 0x00222000UL
#define ANCHOR_MAGIC 0x48434E41UL

int main(void)
{
    HANDLE h;
    ULONG buf[6] = {0, 0, 0, 0, 0, 0};
    DWORD ret = 0;
    BOOL ok;

    h = CreateFileW(L"\\\\.\\AnchorFilter", GENERIC_READ | GENERIC_WRITE,
                    0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("OPEN_FAILED err=%lu\n", GetLastError());
        return 1;
    }

    ok = DeviceIoControl(h, IOCTL_ANCHOR_QUERY, NULL, 0, buf, sizeof(buf), &ret, NULL);
    if (ok) {
        printf("AttachCount=%lu DenyCount=%lu ProtectedCount=%lu TotalCreate=%lu TotalSetInfo=%lu Magic=0x%08lX\n",
               buf[0], buf[1], buf[2], buf[3], buf[4], buf[5]);
        CloseHandle(h);
        return 0;
    }

    printf("IOCTL_FAILED err=%lu\n", GetLastError());
    CloseHandle(h);
    return 2;
}
