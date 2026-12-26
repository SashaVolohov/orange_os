#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint64_t addr;
    const char* name;
} kernel_symbol_t;

const char* resolve_symbol(uint64_t addr, uint64_t* offset);