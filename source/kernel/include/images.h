#include <stdint.h>
#include <stddef.h>

uint8_t* decode_image_to_bmp(const uint8_t* raw_data, size_t raw_size, size_t* out_bmp_size);