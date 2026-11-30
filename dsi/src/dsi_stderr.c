/* The game declares `extern void* stderr` (it is freestanding); newlib's
 * stderr is a macro. This is the symbol, set from main(). No stdio.h here. */
void *stderr;

void dsi_stderr_init(void *f) {
    stderr = f;
}
