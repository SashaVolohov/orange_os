gcc -ffreestanding -fno-pie -no-pie -mno-red-zone -O0 -c main.c -o main.o
ld -m elf_x86_64 -static -Ttext=0x400000 --nmagic main.o -o TEST.ELF