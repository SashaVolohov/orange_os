#include "symbols.h"

__attribute__((weak)) kernel_symbol_t kernel_symbols[] = {
    { 0, NULL }
};
__attribute__((weak)) size_t kernel_symbols_count = 0;

const char* resolve_symbol(uint64_t addr, uint64_t* offset) {
    if (kernel_symbols_count == 0) return NULL;

    size_t left = 0;
    size_t right = kernel_symbols_count;

    while (left < right) {
        size_t mid = left + (right - left) / 2;
        if (kernel_symbols[mid].addr <= addr) {
            left = mid + 1;
        } else {
            right = mid;
        }
    }

    if (left == 0) return NULL;

    size_t idx = left - 1;
    if (addr - kernel_symbols[idx].addr > 0x10000) return NULL;

    if (offset) {
        *offset = addr - kernel_symbols[idx].addr;
    }
    return kernel_symbols[idx].name;
}