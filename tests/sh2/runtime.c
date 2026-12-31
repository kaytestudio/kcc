// Just enough of a C library to print from a test program. QEMU's "r2d" machine
// has a serial port and a switch to turn it off.
#include <stdarg.h>

static int ready;

static void put(char c) {
    if (!ready) {
        ready = 1;
        *(volatile unsigned short *)0xffe80008 = 0x30;
    }
    while (!(*(volatile unsigned short *)0xffe80010 & 0x20)) ;
    *(volatile unsigned char *)0xffe8000c = c;
}

static char digit(unsigned *v, unsigned base) {
  unsigned q = 0, r = 0;
  for (int i = 31; i >= 0; i--) { r = r << 1 | (*v >> i & 1); if (r >= base) { r -= base; q |= 1u << i; } }
  *v = q; return "0123456789abcdef"[r];
}
static int fmt(const char *f, va_list ap) {
  for (; *f; f++) {
    if (*f != '%') { put(*f); continue; }
    f++;
    int w = 0, z = 0, left = 0, n = 0, k = 0, neg = 0;
    if (*f == '-') { left = 1; f++; }
    if (*f == '0') { z = 1; f++; }
    while (*f >= '0' && *f <= '9') w = w * 10 + *f++ - '0';
    while (*f == 'l' || *f == 'h' || *f == 'z') f++;
    char t[40], r[40]; const char *s = 0;
    if (*f == '%') { put('%'); continue; }
    if (*f == 'c') { t[0] = va_arg(ap, int); t[1] = 0; s = t; if (!t[0]) { put(0); continue; } }
    else if (*f == 's') { s = va_arg(ap, const char *); if (!s) s = "(null)"; }
    else {
      unsigned v = va_arg(ap, unsigned);
      if ((*f == 'd' || *f == 'i') && (int)v < 0) { neg = 1; v = -v; }
      unsigned base = *f == 'x' || *f == 'X' || *f == 'p' ? 16 : *f == 'o' ? 8 : 10;
      do r[k++] = digit(&v, base); while (v);
      if (neg) t[n++] = '-';
      if (z) while (k + n < w) r[k++] = '0';
      while (k) t[n++] = r[--k];
      t[n] = 0; s = t;
    }
    int len = 0; while (s[len]) len++;
    if (!left) for (int i = len; i < w; i++) put(' ');
    for (int i = 0; i < len; i++) put(s[i]);
    if (left) for (int i = len; i < w; i++) put(' ');
  }
  return 0;
}
int printf(const char *f, ...) { va_list a; va_start(a, f); fmt(f, a); va_end(a); return 0; }

void finish(int result) {
    printf("exit %d\n", result);
    while (!(*(volatile unsigned short *)0xffe80010 & 0x40)) ;
    *(volatile unsigned short *)0xa4000030 = 1;
    for (;;) ;
}
