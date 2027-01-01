// rt_proc.h - part of rt.c, only for programs that use it (HUZ_RT_PROC in rt.h): this program, what is around it, and
// other programs.

int64_t huz_os_now(void) {
  huz_outside = 1;
#ifdef _WIN32
  FILETIME t;
  GetSystemTimePreciseAsFileTime(&t); // steps of 100 ns since 1601
  return (int64_t)(((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime) - 116444736000000000ull) * 100;
#elif defined __linux__ && defined HUZ_NO_LIBC
  int64_t t[2];
  kernel(__NR_clock_gettime, 0, (int64_t)t, 0, 0, 0, 0); // CLOCK_REALTIME
  return t[0] * 1000000000 + t[1];
#else
  struct timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  return t.tv_sec * 1000000000ll + t.tv_nsec;
#endif
}
