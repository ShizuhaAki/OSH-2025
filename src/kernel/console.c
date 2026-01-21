#include "common/sem.h"
#include "common/spinlock.h"
#include <kernel/console.h>
#include <aarch64/intrinsic.h>
#include <kernel/sched.h>
#include <driver/uart.h>

#define CTRL(c) (c - '@')
struct console cons;

void console_init()
{
    init_spinlock(&cons.lock);
    init_sem(&cons.sem, 0);
    cons.read_idx = 0;
    cons.write_idx = 0;
    cons.edit_idx = 0;
}

/**
 * console_write - write to uart from the console buffer.
 * @ip: the pointer to the inode
 * @buf: the buffer
 * @n: number of bytes to write
 */
isize console_write(Inode *ip, char *buf, isize n)
{
    inodes.unlock(ip);
    acquire_spinlock(&cons.lock);
    for (isize i = 0; i < n; i++) {
        uart_put_char(buf[i]);
    }
    release_spinlock(&cons.lock);
    inodes.lock(ip);
    return n;
}

/**
 * console_read - read to the destination from the buffer
 * @ip: the pointer to the inode
 * @dst: the destination
 * @n: number of bytes to read
 */
isize console_read(Inode *ip, char *dst, isize n)
{
    isize len = n;
    inodes.unlock(ip);
    acquire_spinlock(&cons.lock);

    while (len > 0) {
        while (cons.read_idx == cons.write_idx) {
            _lock_sem(&cons.sem);
            release_spinlock(&cons.lock);
            if (!_wait_sem(&cons.sem, 1)) {
                inodes.lock(ip);
                return -1;
            }
            acquire_spinlock(&cons.lock);
        }

        char c = cons.buf[cons.read_idx % IBUF_SIZE];
        cons.read_idx++;
        if (c == CTRL('D')) {
            if (len < n) {
                cons.read_idx--;
            }
            break;
        }

        *dst = c;
        dst++;
        len--;

        // Endl
        if (c == '\n') {
            break;
        }
    }

    release_spinlock(&cons.lock);
    inodes.lock(ip);
    return n - len;
}

void console_intr(char c)
{
    acquire_spinlock(&cons.lock);
    switch(c) {
    case '\x7f':
        // backspace
        if (cons.edit_idx != cons.write_idx) {
            cons.edit_idx--;
            uart_put_char('\b');
            uart_put_char(' ');
            uart_put_char('\b');
        }
        break;
    case CTRL('U'):
        while (cons.edit_idx != cons.write_idx &&
               cons.buf[(cons.edit_idx + IBUF_SIZE - 1) % IBUF_SIZE] != '\n') {
            cons.edit_idx--;
            uart_put_char('\b');
            uart_put_char(' ');
            uart_put_char('\b');
        }
        break;
    case CTRL('D'):
        cons.write_idx = cons.edit_idx;
        [[fallthrough]];
    default:
        if (c == '\r') {
            c = '\n';
        }

        cons.buf[cons.edit_idx++ % IBUF_SIZE] = c;
        uart_put_char(c);

        // Flush
        if (c == '\n' || c == CTRL('D')) {
            cons.write_idx = cons.edit_idx;
            post_all_sem(&cons.sem);
        }
        break;
    }
    release_spinlock(&cons.lock);
}