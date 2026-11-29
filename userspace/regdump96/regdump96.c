// regdump96：按清单（每行 "名字 0x绝对寄存器"）通过 PhxBringup 选择子 2（READREGS，root）把每个寄存器读两遍（只读）
// 用法: sudo regdump96 清单.txt > 输出.txt   输出每行 "名字 0x地址 0x第一遍 0x第二遍"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <IOKit/IOKitLib.h>
static io_connect_t conn;
static int rd(uint32_t reg, uint32_t *out) {
  uint64_t in[3] = { reg, 1, 0xFFFFFFFFull }; size_t sz = 4;
  return IOConnectCallMethod(conn, 2, in, 3, NULL, 0, NULL, NULL, out, &sz) == KERN_SUCCESS ? 0 : -1;
}
int main(int c, char **v) {
  if (c < 2) { fprintf(stderr, "用法: sudo regdump96 清单.txt\n"); return 1; }
  FILE *f = fopen(v[1], "r"); if (!f) { perror(v[1]); return 1; }
  static char names[4096][64]; static uint32_t regs[4096]; int n = 0;
  while (n < 4096 && fscanf(f, "%63s %x", names[n], &regs[n]) == 2) n++;
  fclose(f);
  io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PhxBringup"));
  if (!s) { fprintf(stderr, "找不到 PhxBringup\n"); return 1; }
  kern_return_t kr = IOServiceOpen(s, mach_task_self(), 0x4E34384E, &conn); IOObjectRelease(s);
  if (kr) { fprintf(stderr, "IOServiceOpen 失败 0x%x\n", kr); return 1; }
  { uint64_t in[2] = { 1, 0 }, out[4]; uint32_t no = 4;
    kr = IOConnectCallMethod(conn, 0, in, 2, NULL, 0, out, &no, NULL, NULL);
    if (kr) { fprintf(stderr, "HELLO 失败 0x%x\n", kr); IOServiceClose(conn); return 1; } }
  static uint32_t a[4096], b[4096]; static int ok[4096];
  for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < n; i++) ok[i] = (pass ? rd(regs[i], &b[i]) : rd(regs[i], &a[i])) == 0 && (pass == 0 || ok[i]);
  IOServiceClose(conn);
  for (int i = 0; i < n; i++)
    if (ok[i]) printf("%s 0x%X 0x%08X 0x%08X\n", names[i], regs[i], a[i], b[i]);
    else printf("%s 0x%X 失败 失败\n", names[i], regs[i]);
  return 0;
}
