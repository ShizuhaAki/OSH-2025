#if defined(__aarch64__) || defined(__arm__)
      __asm(".globl printk\nprintk:\nb printf");
#elif defined(__x86_64__) || defined(__i386__) 
      __asm(".globl printk\nprintk:\njmp printf");
#else
#error "Unsupported architecture'
#endif