// LD_PRELOAD shim that simulates system suspends for clock tests (plan §6.9 R7, G41).
// CLOCK_BOOTTIME and CLOCK_REALTIME (and gettimeofday/time) get an offset, in whole seconds,
// read from the file named by $SUSPENDSHIM_FILE (re-read at most every 200 ms of real time);
// CLOCK_MONOTONIC is left alone, which is what a real suspend does on Linux.  Writing a bigger
// number into the file = "the device slept for that many more seconds".
// SUSPENDSHIM_MONO=1 also moves CLOCK_MONOTONIC (and its COARSE/RAW variants): the case where a
// clock that should stop during a suspend did not (finding G51's watchdog test).
//   cc -shared -fPIC -O2 -o suspendshim.so suspendshim.c -ldl
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

static int (*real_cg)(clockid_t, struct timespec*);
static long offset_s;
static int mono = -1;
static struct timespec last_check;

static void load(void)
{
  if (!real_cg)
    real_cg = (int (*)(clockid_t, struct timespec*))dlsym(RTLD_NEXT, "clock_gettime");
  struct timespec now;
  real_cg(CLOCK_MONOTONIC, &now);
  long ms = (now.tv_sec - last_check.tv_sec) * 1000 + (now.tv_nsec - last_check.tv_nsec) / 1000000;
  if (last_check.tv_sec != 0 && ms < 200)
    return;
  last_check = now;
  const char* f = getenv("SUSPENDSHIM_FILE");
  FILE* fp = f ? fopen(f, "r") : NULL;
  if (fp)
  {
    long v;
    if (fscanf(fp, "%ld", &v) == 1)
      offset_s = v;
    fclose(fp);
  }
}

int clock_gettime(clockid_t id, struct timespec* ts)
{
  load();
  if (mono < 0)
  {
    const char* m = getenv("SUSPENDSHIM_MONO");
    mono = m && m[0] == '1';
  }
  int r = real_cg(id, ts);
  if (r == 0
      && (id == CLOCK_BOOTTIME || id == CLOCK_REALTIME || id == CLOCK_REALTIME_COARSE
          || (mono && (id == CLOCK_MONOTONIC || id == CLOCK_MONOTONIC_COARSE || id == CLOCK_MONOTONIC_RAW))))
    ts->tv_sec += offset_s;
  return r;
}

int gettimeofday(struct timeval* tv, void* tz)
{
  struct timespec ts;
  (void)tz;
  if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
    return -1;
  tv->tv_sec = ts.tv_sec;
  tv->tv_usec = ts.tv_nsec / 1000;
  return 0;
}

time_t time(time_t* t)
{
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  if (t)
    *t = ts.tv_sec;
  return ts.tv_sec;
}
