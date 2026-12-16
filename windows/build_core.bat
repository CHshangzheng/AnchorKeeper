@echo off
set PATH=C:\msys64\ucrt64\bin;%PATH%
set GCC=C:\msys64\ucrt64\bin\x86_64-w64-mingw32-gcc.exe
set INC=-I C:/msys64/ucrt64/include/ddk
set FLAGS=-m64 -shared -nostdlib -Wl,--subsystem,native -Wl,--entry,DriverEntry -Wl,--image-base,0x140000000 -Wl,--nxcompat -Wl,--dynamicbase -D_WIN32_WINNT=0x0601 -DNTDDI_VERSION=0x06010000 -Wall
"%GCC%" %FLAGS% %INC% -o AnchorCore.sys AnchorCore.c libntoskrnl.a libfltmgr.a > build_core.log 2>&1
echo EXIT=%ERRORLEVEL% >> build_core.log