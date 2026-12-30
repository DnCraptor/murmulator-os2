#include "internal/stdio_impl.h"
#include "internal/__stdio.h"
#include "cmd.h"
#include "sys_table.h"

int __libc() __fflush(FILE *f)
{
	if (!f) {
		int r = 0;
		cmd_ctx_t* ctx = get_cmd_ctx();
		if (!ctx) return 0;
		if (ctx->stdio[1]) r |= __fflush(ctx->stdio[1]);
		if (ctx->stdio[2]) r |= __fflush(ctx->stdio[2]);

		while ((f = __ofl_next(ctx, f))) {
			FLOCK(f);
			if (f->wpos != f->wbase) r |= __fflush(f);
			FUNLOCK(f);
		}

		return r;
	}

	FLOCK(f);

	/* If writing, flush output */
	if (f->wpos != f->wbase) {
		f->write(f, 0, 0);
		if (!f->wpos) {
			FUNLOCK(f);
			return EOF;
		}
	}

	/* If reading, sync position, per POSIX */
	if (f->rpos != f->rend) f->seek(f, f->rpos-f->rend, SEEK_CUR);

	/* Clear read and write modes */
	f->wpos = f->wbase = f->wend = 0;
	f->rpos = f->rend = 0;

	FUNLOCK(f);
	return 0;
}

weak_alias(__fflush, fflush_unlocked);
