#!/bin/bash
set -e

INCLUDES="-I./include -I../kernel/include -I../lwip/src/include -I../BearSSL/inc -I../BearSSL/src"

CFLAGS="-c -m64 -ffreestanding -fno-common -mno-red-zone -mno-mmx -mno-sse -fno-pic -fno-stack-protector -fno-pie -O2"
CFLAGS="$CFLAGS -D_KERNEL -mcmodel=kernel -fno-builtin -fno-asynchronous-unwind-tables"
CFLAGS="$CFLAGS -mpreferred-stack-boundary=4"
CFLAGS="$CFLAGS -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -D_OSI_MONOLITHIC -fno-omit-frame-pointer"

echo "Компиляция приложений OrangeOS..."

mkdir -p build_obj

for file in ./calculator/*.c ./notepad/*.c ./settings/*.c ./explorer/*.c ./task_manager/*.c ./terminal/*.c ./browser/*.c ./regedit/*.c; do
    if [ -f "$file" ]; then
        dir_name=$(dirname "$file")
        file_name=$(basename "$file" .c)
        
        obj_name="build_obj/${dir_name}_${file_name}.o"
        
        echo "Компиляция $file -> $obj_name..."
        gcc $CFLAGS $INCLUDES "$file" -o "$obj_name"
    fi
done

echo "Все приложения OrangeOS успешно скомпилированы в папку build_obj/"