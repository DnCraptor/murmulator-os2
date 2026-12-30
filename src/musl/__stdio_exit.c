#include "internal/stdio_impl.h"
#include "internal/__stdio.h"
#include "cmd.h"
#include "sys_table.h"

static void __libc() close_file(FILE *f)
{
	if (!f) return;
	FFINALLOCK(f);
	if (f->wpos != f->wbase) f->write(f, 0, 0);
	if (f->rpos != f->rend) f->seek(f, f->rpos-f->rend, SEEK_CUR);
}

// The current process is finished: write all, that is still in the buffers
void __libc() __stdio_exit(void)
{
	cmd_ctx_t* ctx = get_cmd_ctx();
	if (!ctx) return;
	for (FILE *f = 0; (f = __ofl_next(ctx, f)); ) close_file(f);
	for (int fd = 0; fd < 3; ++fd) close_file(ctx->stdio[fd]);
}

weak_alias(__stdio_exit, __stdio_exit_needed);
