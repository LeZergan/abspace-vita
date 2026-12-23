#ifndef SAVES_H
#define SAVES_H
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/// The game saves by writing NAME.tmp and renaming it, on the main thread, and it saves
/// a lot: some 17 times while it starts.  A memory card takes about a tenth of a second
/// for each.  These files are kept in memory instead and a thread writes them: complete,
/// synchronised, then renamed, only the newest state if several are waiting.
void saves_init(void);
/// Waits until everything is on the card.  Before the game ends.
void saves_finish(void);
/// Waits until the card holds a file for every save in this folder.  Before it is listed.
void saves_folder(const char *path);
/// The size of what the game saved last as `path`, or -1 if the card has it.
long saves_size(const char *path);
/// Waits until `path` is on the card as the game left it.  Before anything else touches it.
void saves_settle(const char *path);

/// A file kept here, or NULL: then open it the ordinary way.
FILE *saves_open(const char *path, const char *mode);
/// Whether the rename was one of ours; it is done then.
bool saves_rename(const char *from, const char *to);

bool saves_is(const FILE *f);
bool saves_is_fd(int fd);
long saves_fd_size(int fd);
int saves_fileno(FILE *f);
int saves_close(FILE *f);
size_t saves_read(void *to, size_t size, size_t count, FILE *f);
size_t saves_write(const void *from, size_t size, size_t count, FILE *f);
int saves_seek(FILE *f, long offset, int whence);
long saves_tell(FILE *f);
int saves_eof(FILE *f);
int saves_getc(FILE *f);
char *saves_gets(char *to, int n, FILE *f);
#endif
