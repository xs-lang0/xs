#ifndef XS_EVERYWHERE_H
#define XS_EVERYWHERE_H

/* `xs build --everywhere app.xs` writes one file that runs as a Windows
   exe, as a shell script that starts a bundled Linux / macOS xs, and as a
   web page running xs.wasm. runtimes_dir may be NULL; includes are extra
   files / folders to pack, relative to the current directory. */
int xs_build_everywhere(const char *src, const char *out, const char *runtimes_dir,
                        const char *const *includes, int nincludes, int offline);

/* Called first thing in main. When this process is one of those files (or
   was started by its launcher), unpacks the app and rewrites argv to
   `xs -- <main.xs> args...`. Returns 1 if argv was replaced. */
int xs_app_prepare(int *argc, char ***argv);

#endif
