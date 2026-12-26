org 8000h

include "init_16.asm"
include "init_32.asm"

include "system_font.asm"
include "kernel_functions.asm"
include "exceptions.asm"
include "memory_manager.asm"
include "ata.asm"
include "scheduler.asm"
include "system_timer.asm"
include "floppy.asm"
include "keyboard.asm"
include "fat.asm"
include "mouse.asm"
include "com.asm"
include "lpt.asm"
include "cmos.asm"
include "acpi.asm"
include "apic.asm"
include "atapi.asm"
include "cdfs.asm"

long_start:

mov ax, 10h
mov ds, ax
mov es, ax
mov fs, ax
mov ss, ax
mov esp, 7000h
mov gs, ax

call memory_init
call videomem_init
call allocator_init

LIDT [IDTR]

call com1_init
call com2_init

call init_rtc

mov rsi, 0
mov esi, [lfb_buffer_addr]
mov eax, 480000

gui_screen:

mov [rsi], byte 0
mov [rsi+1], byte 0
mov [rsi+2], byte 0
mov [rsi+3], byte 0

dec eax
add rsi, 4
cmp eax, 00h
jne gui_screen
je continue

continue:

mov r13, orange_os_start
mov r15d, 320
mov r14d, 550
mov cl, 0FFh
mov bh, 0FFh
mov bl, 0FFh
mov ch, 0FFh
call draw_text

; 1A00h - начало
; [1900h] - конец

mov r8, 1A00h
mov r11d, 40
mov r9, 0

print_memory_map:
    push r8
    push rsi
    push rbx

    mov ebx, [r8 + 16]
    cmp ebx, 1
    jne .restore_and_done

    mov rdi, [r8]
    mov rcx, [r8 + 8]

    test rcx, rcx
    jz .restore_and_done

    mov rbx, rdi
    add rbx, rcx
    
    add rdi, 0xFFF
    and rdi, not 0xFFF

.loop_pages:
    cmp rdi, rbx
    jae .restore_and_done

    push rax
    push rcx
    push rdx
    push rdi
    push r8
    
    call free_page
    
    pop r8
    pop rdi
    pop rdx
    pop rcx
    pop rax

    add rdi, 4096
    jc .restore_and_done

    jmp .loop_pages

.restore_and_done:
    pop rbx
    pop rsi
    pop r8
    jmp .done

.done:

mov rdx, 0
mov dx, [1800h]
add r8, rdx
add r11d, 20
add r9, 1

mov rbx, 0
mov bx, [1900h]
cmp r8, rbx
jne print_memory_map

protect_core:
    mov rdi, 0x0
    mov rcx, [bitmap_end]

.loop_protect:
    cmp rdi, rcx
    jae .pmm_fully_ready

    mov rbx, rdi
    shr rbx, 12
    
    mov rdx, [ptv_end]
    
    bts [rdx], rbx          

    add rdi, 4096
    jmp .loop_protect

.pmm_fully_ready:

call kheap_init
call tasking_init

lea rdi, [tss0]
mov rcx, 13
xor rax, rax
rep stosq

lea rbx, [tss0]
mov rax, rsp
mov [rbx + TSS64_rsp0], rax

call alloc_page
add rax, 4096
and rax, not 0xF
mov [rbx + TSS64_ist1], rax
mov [bsp_factory_ist1], rax

mov word [rbx + TSS64_iomap_base], 104

call install_tss_descriptor

lgdt [GDTR_64]

mov ax, 0x28
ltr ax

cmp [loading_type], 2
jne .find_kernel

mov [loop_sectors_count], 64

.find_kernel:

call iso9660_init
cmp rax, -1
jne .boot_cdfs

call fat32_boot_kernel
cmp rax, -1
je kernel_not_found

mov [2000h], rax
jmp kernel_loaded

.boot_cdfs:

call alloc_page
test rax, rax
jz memory_management

mov [root_cd_buffer], rax

mov rdi, rax
mov esi, [root_lba]
mov rcx, 1
call read_sectors_to_high_memory

mov rdi, [root_cd_buffer]
mov rsi, kernel_file
mov rdx, 12

call iso9660_find_entry

test rax, rax
jz kernel_not_found


mov [setup_lba], rax
mov [setup_size], rcx




mov r15, rcx
add r15, 16384
mov r14, 0

alloc_pages_for_kernel:

call alloc_page
test rax, rax
jz memory_management

add r14, 4096

cmp r14, 4096
je write_kernel_addr

cmp r14, r15
jle alloc_pages_for_kernel

jmp draw_progress

write_kernel_addr:
mov [2000h], rax

jmp alloc_pages_for_kernel

draw_progress:

mov rdx, 0
mov rax, r15
mov rbx, 2048
div rbx

mov [needed_progress], rax

.check_sectors:

mov rdx, 0
mov rax, [setup_size]
mov rbx, 2048

div rbx

cmp rdx, 0
ja .add_rax

jmp .load_file

.add_rax:
add rax, 1

.load_file:

push rax

mov rsi, 0
mov esi, [lfb_buffer_addr]

mov eax, 480000

.load_file_gui_screen:

mov [rsi], byte 0
mov [rsi+1], byte 0
mov [rsi+2], byte 0
mov [rsi+3], byte 0

dec eax
add rsi, 4
cmp eax, 00h
jne .load_file_gui_screen
je .file_continue

.file_continue:

mov r13, kernel_start
mov r15d, 330
mov r14d, 550
mov cl, 0FFh
mov bh, 0FFh
mov bl, 0FFh
mov ch, 0FFh
call draw_text

pop rax

mov rdi, [2000h]
mov rsi, [setup_lba]
mov rcx, rax
call read_sectors_to_high_memory

kernel_loaded:

call init_pic

call init_acpi
call init_apic

call init_io_apic_keyboard
call init_io_apic_irq2
call init_io_apic_irq3
call init_io_apic_irq4
call init_io_apic_irq5
call init_io_apic_irq6
call init_io_apic_irq7
call init_io_apic_irq8
call init_io_apic_irq9
call init_io_apic_irq10
call init_io_apic_irq11
call init_io_apic_irq12
call init_io_apic_irq13
call init_io_apic_irq14
call init_io_apic_irq15

mov r12, [2000h]

prepare_and_load_kernel:
    cmp dword [r12], 0x464C457F
    jne .error_format

    mov rbx, [r12 + 0x20]
    add rbx, r12
    movzx rcx, word [r12 + 0x38]

.loop_segments:
    push rcx

    cmp dword [rbx], 1
    jne .skip_segment

    mov r8, [rbx + 0x10]
    mov r9, [rbx + 0x28]
    
    mov rdi, r8
    and rdi, 0xFFFFFFFFFFFFF000

    mov rdx, r8
    add rdx, r9
    sub rdx, rdi
    add rdx, 4095
    shr rdx, 12

.loop_map_pages:
    push rdx
    push rdi

    call alloc_page
    test rax, rax
    jz .error_out_of_memory

    mov rsi, rax
    
    mov rdi, [rsp]
    
    mov rdx, 0x03
    
    call map_page
    test rax, rax
    jz .error_paging_fail

    pop rdi
    pop rdx
    
    add rdi, 4096
    dec rdx
    jnz .loop_map_pages

    mov rsi, [rbx + 0x08]
    add rsi, r12
    
    mov rdi, [rbx + 0x10]
    mov rcx, [rbx + 0x20]
    
    push rdi
    push rcx
    rep movsb
    pop rcx
    pop rdi

    mov rdi, [rbx + 0x10]
    mov rcx, [rbx + 0x20]
    add rdi, rcx
    
    mov rcx, rdx
    sub rcx, [rbx + 0x20]
    jbe .skip_segment

    add rcx, 4095
    and rcx, 0xFFFFFFFFFFFFF000

    xor al, al
    rep stosb      

.skip_segment:
    movzx r13, word [r12 + 0x36]
    add rbx, r13
    pop rcx
    dec rcx
    jnz .loop_segments

    mov r15, [r12 + 0x18]

    cli

    mov rax, [mb_memory]
    mov rbx, [pt_begin]
    mov rcx, [pt_end]
    mov rdx, [ptv_end]
    mov r8, [bitmap_end]
    mov r9d, [lfb_buffer_addr]
    mov r10, [lapic_base_addr]
    mov r11, [timer_ticks]
    mov r12, [process_table_ptr]
    mov r13, [kheap_current_end]
    mov r14, [acpi_rsdp_addr]
    mov rdi, boot_info

    jmp r15

.error_format:
    jmp kernel_not_found
    
.error_out_of_memory:
    jmp kernel_not_found
    
.error_paging_fail:
    jmp kernel_not_found

read_sectors_to_high_memory:
    push rbp
    mov rbp, rsp
    push rbx
    push r12
    push r13
    push r14

    mov r12, rdi
    mov r13, rsi
    mov r14, rcx

.loop_sectors:
    cmp r14, 0
    je .success

    mov [dap_structure.sectors_count], 1
    mov [dap_structure.target_lba], r13

    mov rax, bounce_buffer
    and rax, 0x000F
    mov [dap_structure.buffer_offset], ax
    
    mov rax, bounce_buffer
    shr rax, 4
    mov [dap_structure.buffer_segment], ax

    movzx rdi, byte [loading_drive]
    lea rsi, [dap_structure]
    call call_bios_int13

    mov rsi, bounce_buffer
    mov rdi, r12
    mov rcx, [loop_sectors_count]
    cld
    rep movsq

    mov r12, rdi
    inc r13
    dec r14
    jmp .loop_sectors

.success:
    mov rax, 0
    jmp .done

.error:
    mov rax, -1

.done:
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

kernel_not_found:
cli

mov rsi, 0
mov esi, [lfb_buffer_addr]

mov eax, 480000

mov [rsi], byte 0
mov [rsi+1], byte 0
mov [rsi+2], byte 0
mov [rsi+3], byte 0

mov r13, kernel_not_found_text
mov r15d, 0
mov r14d, 0
mov cl, 0FFh
mov bh, 0FFh
mov bl, 0FFh
mov ch, 0FFh
call draw_text

mov r13, kernel_file
mov r15d, 0
mov r14d, 20
mov cl, 0FFh
mov bh, 0FFh
mov bl, 0FFh
mov ch, 0FFh
call draw_text

mov r13, kernel_not_found_text_hint
mov r15d, 0
mov r14d, 40
mov cl, 0FFh
mov bh, 0FFh
mov bl, 0FFh
mov ch, 0FFh
call draw_text

hlt
jmp $

fat32_boot_kernel:

    cmp dword [0x7C52], 'FAT3'
    jne .fail
    cmp byte [0x7C56], '2'
    jne .fail

    mov eax, [0x7C1C]
    movzx ebx, word [0x7C0E]
    add eax, ebx
    mov [fat32_fat_lba], eax

    movzx ecx, byte [0x7C10]
    mov ebx, [0x7C24]
.calc_data:
    add eax, ebx
    loop .calc_data
    mov [fat32_data_lba], eax

    movzx eax, byte [0x7C0D]
    mov [fat32_sec_per_clus], rax

    call alloc_page
    test rax, rax
    jz .fail
    mov [fat32_work_buf], rax

    call alloc_page
    test rax, rax
    jz .fail
    mov [fat32_fat_cache], rax
    mov qword [fat32_cached_lba], -1

    mov eax, [0x7C2C]
    mov [fat32_curr_clus], eax

.search_clus:
    mov eax, [fat32_curr_clus]
    cmp eax, 0x0FFFFFF8
    jae .fail

    call fat32_clus_to_lba
    mov r12, rax
    mov r13, [fat32_sec_per_clus]

.search_sector:
    mov rdi, [fat32_work_buf]
    mov rsi, r12
    mov rcx, 1
    call read_sectors_to_high_memory
    test rax, rax
    jnz .fail

    mov rcx, 16
    mov rsi, [fat32_work_buf]

.scan_entries:
    cmp byte [rsi], 0x00
    je .fail
    cmp byte [rsi], 0xE5
    je .next_ent
    test byte [rsi + 11], 0x18
    jnz .next_ent

    mov rax, 'OROSKRNL'
    cmp [rsi], rax
    jne .next_ent
    cmp word [rsi + 8], 'EL'
    jne .next_ent
    cmp byte [rsi + 10], 'F'
    je .found

.next_ent:
    add rsi, 32
    loop .scan_entries

    inc r12
    dec r13
    jnz .search_sector

    mov eax, [fat32_curr_clus]
    call fat32_next_cluster
    mov [fat32_curr_clus], eax
    jmp .search_clus

.found:
    mov eax, [rsi + 28]
    test eax, eax                       ; защита от пустого файла (0 байт)
    jz .fail
    mov [fat32_file_size], rax

    movzx eax, word [rsi + 20]
    shl eax, 16
    mov ax, [rsi + 26]
    mov [fat32_curr_clus], eax

    ; Выделяем страницы строго под размер файла
    mov rcx, [fat32_file_size]
    add rcx, 4095
    shr rcx, 12
    call alloc_page
    test rax, rax
    jz .fail
    mov [fat32_kernel_buf], rax
    mov rdi, rax
    dec rcx
    jz .start_read
.alloc_rest:
    push rcx
    push rdi
    call alloc_page
    pop rdi
    pop rcx
    test rax, rax
    jz .fail
    loop .alloc_rest

.start_read:
    ; r12 = сколько всего 512-байтных секторов нужно прочитать для файла
    mov r12, [fat32_file_size]
    add r12, 511
    shr r12, 9

.read_clusters:
    test r12, r12                       ; все сектора файла прочитаны?
    jz .success

    mov eax, [fat32_curr_clus]
    cmp eax, 0x0FFFFFF8
    jae .fail                           ; цепочка оборвалась раньше размера файла

    push rdi
    call fat32_clus_to_lba
    mov rsi, rax                        ; начальный LBA кластера

    mov rcx, [fat32_sec_per_clus]
    cmp rcx, r12                        ; если в кластере больше секторов, чем осталось у файла,
    cmova rcx, r12                      ; читаем только остаток r12
    sub r12, rcx                        ; уменьшаем счётчик оставшихся секторов

    pop rdi
    push rcx                            ; сохраняем число реально прочитанных секторов
    call read_sectors_to_high_memory
    pop rcx
    test rax, rax
    jnz .fail

    test r12, r12                       ; если файл уже дочитан, не делаем лишний запрос в FAT
    jz .success

    mov eax, [fat32_curr_clus]
    call fat32_next_cluster
    mov [fat32_curr_clus], eax
    jmp .read_clusters

.success:
    mov rax, [fat32_kernel_buf]
    mov rdx, [fat32_file_size]
    ret

.fail:
    mov rax, -1
    ret

fat32_clus_to_lba:
    sub eax, 2
    imul rax, [fat32_sec_per_clus]
    mov edx, [fat32_data_lba]
    add rax, rdx
    ret

fat32_next_cluster:
    shl eax, 2
    mov edx, eax
    shr eax, 9
    and edx, 511
    add eax, [fat32_fat_lba]

    cmp rax, [fat32_cached_lba]
    je .cached

    mov [fat32_cached_lba], rax
    push rdi
    push rdx
    mov rdi, [fat32_fat_cache]
    mov esi, eax
    mov rcx, 1
    call read_sectors_to_high_memory
    pop rdx
    pop rdi

.cached:
    mov rsi, [fat32_fat_cache]
    mov eax, [rsi + rdx]
    and eax, 0x0FFFFFFF
    ret

fat32_fat_lba       dd 0
fat32_data_lba      dd 0
fat32_curr_clus     dd 0
fat32_sec_per_clus  dq 0
fat32_file_size     dq 0
fat32_work_buf      dq 0
fat32_fat_cache     dq 0
fat32_kernel_buf    dq 0
fat32_cached_lba    dq -1

show_loading_progress:

    mov rax, [current_progress]
    mov rbx, 100
    mul rbx

    mov rcx, [needed_progress]
    div rcx

    mov rbx, 8
    mul rbx
    sub rax, 10

    mov cl, 0x80
    mov bh, 0x80
    mov bl, 0x80
    mov ch, 0xFF

    mov r14d, 570

.loop_y:
    mov r15d, 10

.loop_x:

    cmp r15, rax
    jle .white_color
    
    mov cl, 0x80
    mov bh, 0x80
    mov bl, 0x80
    mov ch, 0xFF

    jmp .draw

.white_color:
    mov cl, 0xFF
    mov bh, 0xFF
    mov bl, 0xFF
    mov ch, 0xFF

.draw:

    push r14
    push r15
    push rcx
    push rbx

    call draw_pixel

    pop rbx
    pop rcx
    pop r15
    pop r14

    inc r15d
    cmp r15d, 790
    jle .loop_x

    inc r14d
    cmp r14d, 590
    jle .loop_y

hlt
jmp show_loading_progress

kernel_idle_task:
hlt
jmp kernel_idle_task

kernel_not_found_text db 'OrangeOS could not start because the following file is missing or corrupt:',0
kernel_not_found_text_hint db 'Please re-install a copy of the above file.',0

fat_main_files dq 0
loop_sectors_count dq 256
fat_filename db '00000000000',0
file_addr dq 0
kernel_file db 'OROSKRNL.ELF',0
orange_os_start db 'Loading OrangeOS Setup...',0
kernel_start db 'Loading OROSKRNL.ELF...',0
current_progress dq 0
needed_progress dq 0
kernel_list dq 0

root_cd_buffer dq 0
setup_lba dq 0
setup_size dq 0


efer_bsod dd 0
is_kernel db 0