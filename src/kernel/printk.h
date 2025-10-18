#pragma once

extern void putch(char);

void printk_init();
__attribute__((format(printf, 1, 2))) void printk(const char *, ...);

#define debugk(fmt, ...) ;//printk("[DEBUG] %s: " fmt, __func__, ##__VA_ARGS__)

#define warnk(fmt, ...) ;//printk("[WARN] %s: " fmt, __func__, ##__VA_ARGS__)

#define errk(fmt, ...) ;//printk("[ERROR] %s: " fmt, __func__, ##__VA_ARGS__)
