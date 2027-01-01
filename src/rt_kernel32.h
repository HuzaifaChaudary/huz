// rt_kernel32.h - part of rt_win.h: what the runtime wants from kernel32.dll, where every Windows has the same. Written by
// hand, because the headers of Windows are not there when a program is built on another system. tests/numbers.py
// compares it with them.
#pragma once
#include <stddef.h>
#include <stdint.h>

// KERNEL32(type, name, arguments) declares a function of the library.
#ifdef HUZ_LINKED // with linker.c, which finds the library in front of the exclamation mark
#ifdef __x86_64__
#define CALLBACK __attribute__((ms_abi)) // how Windows calls functions
#else
#define CALLBACK
#endif
#define KERNEL32(type, name, arguments) CALLBACK type name arguments __asm__("kernel32.dll!" #name)
#else
#define CALLBACK
#define KERNEL32(type, name, arguments) __declspec(dllimport) type name arguments
#endif

typedef void *HANDLE;
typedef int32_t BOOL, LONG;
typedef uint32_t DWORD, UINT, ULONG;

typedef struct _OVERLAPPED OVERLAPPED; // never used: everything here waits
typedef struct _SECURITY_ATTRIBUTES SECURITY_ATTRIBUTES;

typedef union {
  int64_t QuadPart;
} LARGE_INTEGER;

typedef struct {
  DWORD dwLowDateTime, dwHighDateTime;
} FILETIME;

typedef struct EXCEPTION_RECORD {
  DWORD ExceptionCode, ExceptionFlags;
  struct EXCEPTION_RECORD *ExceptionRecord;
  void *ExceptionAddress;
  DWORD NumberParameters;
  uintptr_t ExceptionInformation[15];
} EXCEPTION_RECORD;

typedef struct {
  EXCEPTION_RECORD *ExceptionRecord;
  void *ContextRecord;
} EXCEPTION_POINTERS;

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE ((DWORD)-12)
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define EXCEPTION_ACCESS_VIOLATION 0xc0000005u
#define EXCEPTION_IN_PAGE_ERROR 0xc0000006u
#define EXCEPTION_STACK_OVERFLOW 0xc00000fdu

enum { ERROR_BROKEN_PIPE = 109, CP_UTF8 = 65001, MB_ERR_INVALID_CHARS = 8, EXCEPTION_CONTINUE_SEARCH = 0 };

enum { FILE_SHARE_READ = 1, FILE_SHARE_WRITE = 2, FILE_SHARE_DELETE = 4, FILE_ATTRIBUTE_NORMAL = 0x80 };

enum { CREATE_ALWAYS = 2, OPEN_EXISTING = 3 };

enum { MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, MEM_RELEASE = 0x8000, PAGE_READWRITE = 4 };

KERNEL32(HANDLE, GetStdHandle, (DWORD which));
KERNEL32(BOOL, ReadFile, (HANDLE file, void *p, DWORD n, DWORD *done, OVERLAPPED *how));
KERNEL32(BOOL, WriteFile, (HANDLE file, const void *p, DWORD n, DWORD *done, OVERLAPPED *how));
KERNEL32(BOOL, CloseHandle, (HANDLE h));
KERNEL32(HANDLE, CreateFileW,
         (const wchar_t *path, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security, DWORD how, DWORD attributes,
          HANDLE like));
KERNEL32(BOOL, GetFileSizeEx, (HANDLE file, LARGE_INTEGER *size));
KERNEL32(DWORD, GetLastError, (void));
KERNEL32(int, MultiByteToWideChar, (UINT page, DWORD flags, const char *from, int n, wchar_t *to, int room));
KERNEL32(int, WideCharToMultiByte,
         (UINT page, DWORD flags, const wchar_t *from, int n, char *to, int room, const char *other, BOOL *used));
KERNEL32(void *, VirtualAlloc, (void *p, size_t n, DWORD how, DWORD rights));
KERNEL32(BOOL, VirtualFree, (void *p, size_t n, DWORD how));
KERNEL32(void, GetSystemTimePreciseAsFileTime, (FILETIME * time));
KERNEL32(BOOL, QueryPerformanceFrequency, (LARGE_INTEGER * ticks));
KERNEL32(BOOL, QueryPerformanceCounter, (LARGE_INTEGER * ticks));
KERNEL32(void *, AddVectoredExceptionHandler, (ULONG first, LONG(CALLBACK *handler)(EXCEPTION_POINTERS *)));
KERNEL32(BOOL, SetThreadStackGuarantee, (ULONG * bytes));
KERNEL32(wchar_t *, GetCommandLineW, (void));
KERNEL32(UINT, GetConsoleOutputCP, (void));
KERNEL32(BOOL, SetConsoleOutputCP, (UINT page));
KERNEL32(void, ExitProcess, (UINT code));
