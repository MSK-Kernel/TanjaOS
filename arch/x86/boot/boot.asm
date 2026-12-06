section .multiboot
align 4
MB_MAGIC    equ 0x1BADB002
%ifdef MB_TEXT
MB_FLAGS    equ 0x03
%else
MB_FLAGS    equ 0x07
%endif
%ifndef MB_GFX_W
MB_GFX_W    equ 1024
%endif
%ifndef MB_GFX_H
MB_GFX_H    equ 768
%endif
%ifndef MB_GFX_D
MB_GFX_D    equ 32
%endif
    dd MB_MAGIC
    dd MB_FLAGS
    dd -(MB_MAGIC + MB_FLAGS)
    dd 0, 0, 0, 0, 0
    dd 0
    dd MB_GFX_W, MB_GFX_H, MB_GFX_D

section .multiboot2
align 8
MB2_MAGIC       equ 0xE85250D6
MB2_ARCH        equ 0
MB2_HEADER_LEN  equ mb2_header_end - mb2_header_start
mb2_header_start:
    dd MB2_MAGIC
    dd MB2_ARCH
    dd MB2_HEADER_LEN
    dd -(MB2_MAGIC + MB2_ARCH + MB2_HEADER_LEN)
%ifndef MB_TEXT
    dw 5
    dw 1
    dd 20
    dd MB_GFX_W
    dd MB_GFX_H
    dd MB_GFX_D
%endif
    dw 0
    dw 0
    dd 8
mb2_header_end:

section .text
global _start
extern kernel_main

_start:
    cli

    mov esi, eax
    mov edi, ebx

    lgdt [gdt_ptr]
    jmp 0x08:gdt_ready

gdt_ready:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    mov esp, stack_top
    push edi
    push esi
    call kernel_main
    cli
    hlt

section .data
align 16
gdt_start:
    dq 0x0000000000000000
    dq 0x00CF9A000000FFFF
    dq 0x00CF92000000FFFF
gdt_end:
gdt_ptr:
    dw gdt_end - gdt_start - 1
    dd gdt_start

section .bss
align 16
stack_bottom: resb 65536
stack_top:
