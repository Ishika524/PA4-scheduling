#include "kernel/types.h"
#include "kernel/schedinfo.h"
#include "user/user.h"

#define MAX_PROCS 64
#define MAX_CPUS 8

struct pinfo {
  int pid;
  struct schedinfo si;
  int cpu_pct;
};

static char *
statename(int s)
{
  switch (s) {
  case PS_UNUSED:   return "unused";
  case PS_USED:     return "used";
  case PS_SLEEPING: return "sleep";
  case PS_RUNNABLE: return "runble";
  case PS_RUNNING:  return "run";
  case PS_ZOMBIE:   return "zombie";
  default:          return "???";
  }
}

static void
print_spaces(int count)
{
  while (count-- > 0)
    printf(" ");
}

static void
print_str_pad(const char *s, int width)
{
  int len = strlen(s);
  printf("%s", s);
  if (width > len)
    print_spaces(width - len);
}

static void
print_int_pad(int val, int width)
{
  char buf[16];
  int i = 0;
  int neg = 0;
  if (val < 0) {
    neg = 1;
    val = -val;
  }
  if (val == 0) {
    buf[i++] = '0';
  } else {
    while (val > 0) {
      buf[i++] = '0' + (val % 10);
      val /= 10;
    }
  }
  if (neg)
    buf[i++] = '-';
  int len = i;
  if (width > len)
    print_spaces(width - len);
  while (i > 0)
    printf("%c", buf[--i]);
}

static void
print_hex_pad(int val, int width)
{
  char buf[16];
  int i = 0;
  if (val == 0) {
    buf[i++] = '0';
  } else {
    unsigned int uval = (unsigned int)val;
    while (uval > 0) {
      int d = uval % 16;
      buf[i++] = (d < 10) ? ('0' + d) : ('a' + d - 10);
      uval /= 16;
    }
  }
  buf[i++] = 'x';
  buf[i++] = '0';
  int len = i;
  if (width > len)
    print_spaces(width - len);
  while (i > 0)
    printf("%c", buf[--i]);
}

int
main(int argc, char *argv[])
{
  int delay = 10;
  int max_frames = -1;

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
      delay = atoi(argv[++i]);
    } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
      max_frames = atoi(argv[++i]);
    }
  }

  int frame = 0;
  while (max_frames < 0 || frame < max_frames) {
    static int pids0[MAX_PROCS];
    int n0 = getpids(pids0, MAX_PROCS);
    static int rt0[MAX_PROCS];
    for (int i = 0; i < n0; i++) {
      struct schedinfo si0;
      if (schedinfo(pids0[i], &si0) == 0) {
        rt0[i] = si0.rticks;
      } else {
        rt0[i] = -1;
      }
    }
    int t0 = uptime();

    pause(delay);

    int t1 = uptime();
    int interval = t1 - t0;
    if (interval <= 0)
      interval = 1;

    static int pids1[MAX_PROCS];
    int n1 = getpids(pids1, MAX_PROCS);
    static struct pinfo plist[MAX_PROCS];
    int count = 0;
    int runnable_count = 0;
    static int hart_ticks[MAX_CPUS];
    memset(hart_ticks, 0, sizeof(hart_ticks));

    for (int i = 0; i < n1; i++) {
      struct schedinfo si;
      if (schedinfo(pids1[i], &si) < 0)
        continue;

      plist[count].pid = pids1[i];
      plist[count].si = si;

      if (si.state == PS_RUNNABLE || si.state == PS_RUNNING)
        runnable_count++;

      int prev_rt = -1;
      for (int j = 0; j < n0; j++) {
        if (pids0[j] == pids1[i]) {
          prev_rt = rt0[j];
          break;
        }
      }

      int dr = 0;
      if (prev_rt >= 0 && si.rticks >= prev_rt) {
        dr = si.rticks - prev_rt;
      }
      plist[count].cpu_pct = (dr * 100) / interval;

      if (si.lastcpu >= 0 && si.lastcpu < MAX_CPUS) {
        hart_ticks[si.lastcpu] += dr;
      }

      count++;
    }

    for (int i = 0; i < count - 1; i++) {
      for (int j = i + 1; j < count; j++) {
        if (plist[j].cpu_pct > plist[i].cpu_pct) {
          struct pinfo tmp = plist[i];
          plist[i] = plist[j];
          plist[j] = tmp;
        }
      }
    }

    printf("\x1b[H\x1b[2J");

    int policy = schedpolicy(-1);
    char *pol_str = (policy == POLICY_PRIO) ? "PRIO" : "RR";

    printf("xtop  up %d ticks  procs %d  runnable %d  policy %s\n",
           t1, count, runnable_count, pol_str);

    int h0 = (hart_ticks[0] * 100) / interval;
    int h1 = (hart_ticks[1] * 100) / interval;
    int h2 = (hart_ticks[2] * 100) / interval;
    if (h0 > 100) h0 = 100;
    if (h1 > 100) h1 = 100;
    if (h2 > 100) h2 = 100;
    printf("hart0 %d%%   hart1 %d%%   hart2 %d%%\n", h0, h1, h2);

    printf("  PID NAME            STATE   PRIO  CPU  MASK  SLICE  %%CPU\n");
    for (int i = 0; i < count; i++) {
      print_int_pad(plist[i].pid, 5);
      printf(" ");
      print_str_pad(plist[i].si.name, 15);
      printf(" ");
      print_str_pad(statename(plist[i].si.state), 7);
      print_int_pad(plist[i].si.prio, 5);
      print_int_pad(plist[i].si.lastcpu, 5);
      printf("   ");
      print_hex_pad(plist[i].si.affinity, 4);
      print_int_pad(plist[i].si.slice, 7);
      print_int_pad(plist[i].cpu_pct, 6);
      printf("\n");
    }

    frame++;
  }

  exit(0);
}
