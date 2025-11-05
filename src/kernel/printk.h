#pragma once

extern void putch(char);

void printk_init();
__attribute__((format(printf, 1, 2))) void printk(const char *, ...);

#define DEBUG
#ifdef DEBUG

#define debugk(fmt, ...) printk("[DEBUG] %s: " fmt, __func__, ##__VA_ARGS__)

#define warnk(fmt, ...) printk("[WARN] %s: " fmt, __func__, ##__VA_ARGS__)

#define errk(fmt, ...) printk("[ERROR] %s: " fmt, __func__, ##__VA_ARGS__)

#else

#define debugk(fmt, ...) ;
#define warnk(fmt, ...) ;
#define errk(fmt, ...) ;

#endif