#define TERM_HISTORY_MAX 16

#define PING_ID         0xAFAF
#define PING_DATA_SIZE  32
#define PING_COUNT      4
#define TAB_WIDTH       4

void open_terminal_app();
void term_printf(const char *fmt, ...);
void kputc(char c);
char kgetc_blocking();

#define KBD_BUF_SIZE 128