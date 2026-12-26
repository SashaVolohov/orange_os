org 0xFFFFFFFF80000000

format ELF64

public kernel_start
public pci_devices
public fb_front_buffer
public lfb_buffer_addr
public boot_info
public lfb_mouse_addr
public vbe_hor_size
public vbe_ver_size
public nxe_supported

section '.text' writeable executable

extrn AcpiInitializeSubsystem
extrn AcpiInitializeTables
extrn AcpiLoadTables
extrn AcpiEnableSubsystem
extrn AcpiInitializeObjects

extrn KiInitializeKernel

extrn kp_entry_ap

use64

include "system_font.asm"
include "arch/x86-64/kernel_functions.asm"
include "arch/x86-64/exceptions.asm"
include "arch/x86-64/memory_manager.asm"
include "drivers/storage/ata.asm"
include "arch/x86-64/scheduler.asm"
include "drivers/system_timer.asm"
include "drivers/storage/floppy.asm"
include "drivers/keyboard.asm"
include "drivers/mouse.asm"
include "drivers/com.asm"
include "drivers/lpt.asm"
include "drivers/cmos.asm"
include "drivers/acpi/acpi.asm"
include "drivers/apic.asm"
include "drivers/pci.asm"
include "drivers/audio/hd_audio.asm"
include "drivers/storage/atapi.asm"
include "drivers/storage/cdfs.asm"

kernel_start:

mov [mb_memory], rax
mov [pt_begin], rbx
mov [pt_end], rcx
mov [ptv_end], rdx
mov [bitmap_end], r8
mov [lfb_buffer_addr], r9
mov [lfb_mouse_addr], r9
mov [lapic_base_addr], r10
mov [timer_ticks], r11
mov [process_table_ptr], r12
mov [kheap_current_end], r13
mov [acpi_rsdp_addr], r14

mov [boot_info], rdi

mov rbx, [boot_info] ; Hor size
mov ax, word [rbx]
mov [vbe_hor_size], ax
mov ax, word [rbx+2] ; Ver size
mov [vbe_ver_size], ax
mov al, byte [rbx+4]; Color depth
mov [vbe_color_depth], al

mov rax, [lfb_buffer_addr]
mov [fb_front_buffer], rax

mov dword [current_task_index], 1
mov dword [total_processes], 2

mov rax, cr0
and ax, 0xFFFB
or ax, 0x2
mov cr0, rax

mov rax, cr4
or ax, 3 shl 9
mov cr4, rax

fninit

mov rbx, [process_table_ptr]
mov rax, idle_process_text
mov [rbx], rax
add rbx, 8

push rbx
call alloc_page
pop rbx

test rax, rax
je KeBugMemoryManagement

mov [rbx], rax
fxsave [rax]

add rbx, 8

push rbx
call alloc_page
pop rbx

test rax, rax
je KeBugMemoryManagement

mov [rbx], rax

add rbx, 8

push rbx
call alloc_page
pop rbx

test rax, rax
je KeBugMemoryManagement

mov [rbx], rax
mov [rax], byte '/'
mov [rax+1], byte 0

sub rbx, 24
mov rcx, [rbx + PCB_rsp]
add rcx, 120
mov rdx, kernel_idle_task
mov [rcx], rdx ; Replace RIP of the bootmgr idle process

mov rbx, [process_table_ptr]
add rbx, 112
mov rax, system_process_text
mov [rbx], rax ; System Process
add rbx, 8

push rbx
call alloc_page
pop rbx

test rax, rax
je KeBugMemoryManagement

mov [rbx], rax
fxsave [rax]

add rbx, 8

push rbx
call alloc_page
pop rbx

test rax, rax
je KeBugMemoryManagement

mov [rbx], rax

add rbx, 8

push rbx
call alloc_page
pop rbx

test rax, rax
je KeBugMemoryManagement

mov [rbx], rax

mov [rax], byte '/'
mov [rax+1], byte 0

sub rbx, 24

check_popcnt:
    mov eax, 1
    cpuid

    bt ecx, 23
    jnc .no_popcnt
    jmp .clear_screen

.no_popcnt:
    mov rsi, get_used_memory_mb_no_popcnt
    mov [get_used_memory_mb_ptr], rsi

.clear_screen:

continue:

enable_nxe:
    mov eax, 0x80000001
    cpuid
    test edx, 1 shl 20
    jz .no_nx_support

    mov ecx, 0xC0000080
    rdmsr

    or eax, 1 shl 11
    wrmsr

    mov [nxe_supported], byte 1

.no_nx_support:

mov rdi, 1024 ; Для 32 устройств шины PCI
call kmalloc

test rax, rax
jz memory_management

mov [pci_devices], rax

call pci_scan_bus_linear

call init_dynamic_idt
call init_syscall_interface

and rsp, -16
xor rbp, rbp
call KiInitializeKernel

kernel_idle_task:
hlt
jmp kernel_idle_task

TRAMPOLINE_BASE = 0x8000

public trampoline_start
trampoline_start:
use16
    cli
    cld
    
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    
    lgdt [trampoline_gdt_desc - trampoline_start + TRAMPOLINE_BASE]
    
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    
    jmp 0x08:(trampoline_pm - trampoline_start + TRAMPOLINE_BASE)

use32
trampoline_pm:

    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    
    mov eax, cr4
    or eax, 1 shl 5
    mov cr4, eax
    
    mov eax, dword [ap_target_cr3 - trampoline_start + TRAMPOLINE_BASE]
    mov cr3, eax
    
    mov ecx, 0xC0000080
    rdmsr
    or eax, 1 shl 8
    wrmsr
    
    mov eax, cr0
    or eax, (1 shl 31) or 1 ; CR0.PG = 1, CR0.PE = 1
    mov cr0, eax
    
    jmp 0x18:(trampoline_lm - trampoline_start + TRAMPOLINE_BASE)

use64
trampoline_lm:
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    
    mov rsp, [ap_stack_top]
    
    xor rbp, rbp
    
    mov rax, kp_entry_ap
    call rax

.halt:
    hlt
    jmp .halt

public ap_target_cr3
public ap_stack_top
ap_target_cr3    dq 0
ap_stack_top     dq 0

align 16
trampoline_gdt:
    dq 0
    dq 0x00CF9A000000FFFF
    dq 0x00CF92000000FFFF
    dq 0x00209A0000000000
trampoline_gdt_end:

trampoline_gdt_desc:
    dw trampoline_gdt_end - trampoline_gdt - 1
    dq TRAMPOLINE_BASE + (trampoline_gdt - trampoline_start)

public trampoline_end
trampoline_end:


use64
public vbe_trampoline_start
public vbe_trampoline_end

CODE32_SEL      equ 0x28 
DATA32_SEL      equ 0x10
CODE16_SEL      equ 0x18
DATA16_SEL      equ 0x20
CODE64_SEL      equ 0x08

VBE_DATA_BASE       equ 0x8200
ap_saved_rsp        equ (VBE_DATA_BASE + 0)
ap_vbe_target_cr3       equ (VBE_DATA_BASE + 8)
ap_mode_to_set      equ (VBE_DATA_BASE + 16)
ap_vbe_status       equ (VBE_DATA_BASE + 18)
ap_saved_gdtr       equ (VBE_DATA_BASE + 20)
ap_saved_idtr       equ (VBE_DATA_BASE + 30)
saved_gdtr_ptr      equ (VBE_DATA_BASE + 40)
saved_idtr_ptr      equ (VBE_DATA_BASE + 50)
vbe_jmp_address     equ (VBE_DATA_BASE + 70) ; dq
vbe_jmp_selector    equ (VBE_DATA_BASE + 78) ; dw

vbe_trampoline_start:
    cli

    mov rax, ap_saved_rsp
    mov [rax], rsp
    mov rax, ap_saved_gdtr
    sgdt [rax]
    mov rax, ap_saved_idtr
    sidt [rax]

    mov rax, saved_gdtr_ptr
    mov word [rax], 9
    mov qword [rax + 2], ap_saved_gdtr

    mov rax, saved_idtr_ptr
    mov word [rax], 9
    mov qword [rax + 2], ap_saved_idtr

    mov rax, tmp_gdtr_desc
    
    sub rax, vbe_trampoline_start
    add rax, TRAMPOLINE_BASE
    
    lgdt [rax]

    push CODE32_SEL
    mov rax, TRAMPOLINE_BASE + (.lonely_32bit - vbe_trampoline_start)
    push rax
    retfq

use32
.lonely_32bit:

    mov ax, DATA32_SEL
    mov ds, ax
    mov es, ax
    mov ss, ax

    mov eax, cr0
    and eax, 0x7FFFFFFF         
    mov cr0, eax

    mov ecx, 0xC0000080
    rdmsr
    and eax, not (1 shl 8)
    wrmsr

    jmp CODE16_SEL:(.protected_16bit - vbe_trampoline_start + TRAMPOLINE_BASE)

use16
.protected_16bit:
    mov ax, DATA16_SEL
    mov ds, ax
    mov es, ax
    mov ss, ax

    mov eax, cr0
    and eax, not 1                 
    mov cr0, eax

    jmp 0x0000:(.real_mode - vbe_trampoline_start + TRAMPOLINE_BASE)

.real_mode:
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    
    mov sp, TRAMPOLINE_BASE 

    mov bx, real_idtr_desc - vbe_trampoline_start + TRAMPOLINE_BASE
    lidt [bx]

    mov ax, 0x4F02              
    mov bx, [ap_mode_to_set]
    int 0x10
    
    mov [ap_vbe_status], ax 

    mov eax, cr0
    or eax, 1                   
    mov cr0, eax

    jmp CODE32_SEL:(.back_to_pm32 - vbe_trampoline_start + TRAMPOLINE_BASE)

use32
.back_to_pm32:
    mov ax, DATA32_SEL
    mov ds, ax
    mov es, ax
    mov ss, ax

    mov ecx, 0xC0000080
    rdmsr
    or eax, (1 shl 8)
    wrmsr

    mov eax, [ap_vbe_target_cr3]
    mov cr3, eax

    mov eax, cr0
    or eax, 0x80000000          
    mov cr0, eax

    push 0x08
    mov eax, .back_to_long64 - vbe_trampoline_start + TRAMPOLINE_BASE
    push eax
    retf

use64
.back_to_long64:

    mov rax, ap_saved_rsp
    mov rsp, [rax]    

vbe_final_destination:

    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax

    mov rax, ap_saved_gdtr
    lgdt [rax]
    
    mov rax, ap_saved_idtr
    lidt [rax]

ret

align 4
real_idtr_desc:
    dw 0x3FF
    dd 0x00000000

align 16
tmp_gdt_table:
    dq 0x0000000000000000
    dq 0x00209a0000000000
    dq 0x00cf92000000ffff
    dq 0x00009a000000ffff
    dq 0x000092000000ffff
    dq 0x00cf9a000000ffff

align 4
tmp_gdtr_desc:
    dw $-tmp_gdt_table - 1
    dq (tmp_gdt_table - vbe_trampoline_start + TRAMPOLINE_BASE) 

vbe_trampoline_end:

lfb_buffer_addr dq 0
lfb_mouse_addr dq 0
fb_front_buffer dq 0

vbe_hor_size dw 800
vbe_ver_size dw 600
vbe_color_depth db 32
pci_devices dq 0

boot_info dq 0
idle_process_text db 'System Idle Process',0
system_process_text db 'System',0
nxe_supported db 0