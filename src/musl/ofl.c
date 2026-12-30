#include "internal/stdio_impl.h"
#include "internal/__stdio.h"
#include "internal/__stdlib.h"
#include "sys/ioctl.h"
#include "unistd.h"
#include "cmd.h"
#include "FreeRTOS.h"
#include "task.h"
#include "sys_table.h"

// Opened files of all processes. The scheduler is suspended only for the list itself: writing to a file may wait for something
static FILE *ofl_head = 0;

FILE* __libc() __ofl_add(FILE *f)
{
	vTaskSuspendAll();
	f->owner = get_cmd_ctx();
	f->next = ofl_head;
	if (ofl_head) ofl_head->prev = f;
	ofl_head = f;
	xTaskResumeAll();
	return f;
}

void __libc() __ofl_del(FILE *f)
{
	vTaskSuspendAll();
	if (f->prev) f->prev->next = f->next;
	if (f->next) f->next->prev = f->prev;
	if (ofl_head == f) ofl_head = f->next;
	xTaskResumeAll();
	free(f->getln_buf);
	free(f);
}

/* The next file of the process after f (0 - the first one).
 * Files of other processes should be never touched: their descriptors are not available in this one. */
FILE* __libc() __ofl_next(void *owner, FILE *f)
{
	vTaskSuspendAll();
	f = f ? f->next : ofl_head;
	while (f && f->owner != owner) f = f->next;
	xTaskResumeAll();
	return f;
}

/* stdin, stdout and stderr belong to the process, they are created by the first use.
 * If there is no memory for it, a common one without a buffer is used. */
static FILE* __libc() std_file(int fd)
{
	static FILE no_mem[3];
	static unsigned char no_buf[UNGET];
	struct winsize wsz;
	cmd_ctx_t* ctx = get_cmd_ctx();
	if (ctx && ctx->stdio[fd]) return ctx->stdio[fd];

	const size_t sz = fd == STDERR_FILENO ? 0 : BUFSIZ;
	FILE* f = ctx ? (FILE*)pvPortCalloc(1, sizeof(FILE) + UNGET + sz) : 0;
	if (f) {
		f->buf = (unsigned char*)f + sizeof(FILE) + UNGET;
		f->buf_size = sz;
		ctx->stdio[fd] = f;
	} else {
		f = &no_mem[fd];
		memset(f, 0, sizeof(FILE));
		f->buf = no_buf + UNGET;
	}
	f->fd = fd;
	f->flags = F_PERM | (fd == STDIN_FILENO ? F_NOWR : F_NORD);
	f->lbf = fd == STDOUT_FILENO && !__ioctl(fd, TIOCGWINSZ, &wsz) ? '\n' : EOF;
	f->read = __stdio_read;
	f->write = __stdio_write;
	f->seek = __stdio_seek;
	f->close = __stdio_close;
	f->lock = -1;
	return f;
}

FILE *const __libc() __stdin() {
	return std_file(STDIN_FILENO);
}

FILE *const __libc() __stdout() {
	return std_file(STDOUT_FILENO);
}

FILE *const __libc() __stderr() {
	return std_file(STDERR_FILENO);
}

// The context is not used anymore, so all its files should be already closed (or flushed by __stdio_exit)
void __libc() __stdio_free(void *owner)
{
	cmd_ctx_t* ctx = (cmd_ctx_t*)owner;
	FILE *f;
	while ((f = __ofl_next(ctx, 0))) __ofl_del(f);
	for (int fd = 0; fd < 3; ++fd) {
		vPortFree(ctx->stdio[fd]);
		ctx->stdio[fd] = 0;
	}
}
