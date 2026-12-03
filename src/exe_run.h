#ifndef XS_EXE_RUN_H
#define XS_EXE_RUN_H

/* `xs game.exe` / `xs run game.exe`: native programs go straight to the OS
   (wine for windows programs elsewhere); returns the program's exit code */
int xs_is_exe_path(const char *path);

/* Windows: let the console interpret ANSI colour codes. No-op elsewhere. */
void xs_console_init(void);
int xs_run_exe(const char *path, int argc, char **argv);

#endif
