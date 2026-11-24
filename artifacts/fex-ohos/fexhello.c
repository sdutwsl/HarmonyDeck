static long sc(long n,long a,long b,long c){long r;__asm__ volatile("syscall":"=a"(r):"a"(n),"D"(a),"S"(b),"d"(c):"rcx","r11","memory");return r;}
void _start(void){ const char m[]="FEX-OK: x86_64 translated on HarmonyOS\n"; sc(1,1,(long)m,sizeof(m)-1); sc(60,42,0,0); }
