[bits 16]
[org 0x7c00]

jmp short boot_start
nop

; ----------------------------------------------------------------------------------------------------------------
; FAT12/16 BIOS PARAMETER BLOCK
; ----------------------------------------------------------------------------------------------------------------
db "NAROS   " ; OEM name, exactly 8 bytes
dw 512;       ; Bytes per sector
db 1          ; Sectors per cluster
dw 10         ; Reserved sectors
db 2          ; Number of FATs
dw 224        ; Root directory of entries
dw 2880       ; Total sectors, 1.44 MiB
db 0xf0       ; Removable-media descriptor
dw 9          ; Sectors per FAT
dw 18         ; Sectors per track
dw 2          ; Number of heads
dd 0          ; Hidden sectors
dd 0          ; Large total-sector count

; ----------------------------------------------------------------------------------------------------------------
; FAT12/16 EXTENDED BPB
; ----------------------------------------------------------------------------------------------------------------
db 0x00          ; Bios drive number
db 0x00          ; Reserved
db 0x29          ; Extended boot signature
dd 0x20260920    ; Arbitrary volume serial number
db "NAROS      " ; Volume label, exactly 11 bytes
db "FAT12   "    ; Filesystem name, exactly 8 bytes

boot_start:
    ; Normalize CS if firmware entered as 07c0:0000
    jmp 0x0000:entry_point

; Verify the size of the BPB
%if (boot_start - $$) != 0x3e
    %error "Boot code must start at byte 0x3e - the BPB was expected to take this much space."
%endif

; ----------------------------------------------------------------------------------------------------------------
; Check Compilation Parameters
; ----------------------------------------------------------------------------------------------------------------
%ifndef KERNEL_SECTOR_COUNT
    %error "KERNEL_SECTOR_COUNT must be passed by the build environment."
%endif

; ----------------------------------------------------------------------------------------------------------------
; Entry Point
; ----------------------------------------------------------------------------------------------------------------
entry_point:
    ; INT instructions use the stack to save FLAGS, CS and IP.
    cli
    cld
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7c00
    mov [BOOT_DRIVE], dl

    call initialize_vga
    call determine_dynamic_memory_region
    call load_kernel_from_disk
    call invoke_kernel ; This function will never return, as we've entered 32 bit mode...

initialize_vga:
    mov ah, 0x0
    mov al, VGA_DISPLAY_MODE
    int 0x10
    ret

determine_dynamic_memory_region:
    ; Allocate stack space for the local memory map entry, which is a structure of 24 bytes
    sub esp, 24
    xor ax, ax
    mov es, ax
    xor ebx, ebx

.next_memory_map_entry:
    ; Prepare the interrupt
    mov eax, 0xe820
    mov edx, 0x534D4150
    mov ecx, 24
    mov di, sp
    mov dword [es:di + 20], 1
    int 0x15

    ;
    ; Check whether the interrupt returned a valid entry
    ;

    jc .error ; Read failed, exit
    cmp eax, 0x534D4150 ; Didn't get a valid result
    jne .exit
    cmp ecx, 20 ; Didn't get a valid result
    jb .exit
    cmp dword [es:di + 16], 1 ; Region is not free memory, skip
    jne .continue
    cmp dword [es:di + 0], STACK_POINTER ; Region starts in our stack space, not viable for dynamic memory
    jb .continue

    ; Found a valid memory map entry. This region will be used for dynamic memory allocation.
    ; There might be more and/or bigger memory regions later on, but for now we'll just choose
    ; the first entry.
    mov eax, [es:di + 0] ; Read base address
    mov [DYNAMIC_MEMORY_REGION_LOW],  eax
    add eax, [es:di + 8] ; Add length
    dec eax ; Make the high pointer an inclusive range
    mov [DYNAMIC_MEMORY_REGION_HIGH], eax
    jmp .exit

.continue:
    test ebx, ebx
    jnz .next_memory_map_entry
    jmp .exit

.error:
    mov dword [DYNAMIC_MEMORY_REGION_LOW],  0x0
    mov dword [DYNAMIC_MEMORY_REGION_HIGH], 0x0
    jmp .exit

.exit:
    add esp, 24
    ret

halt:
    sti
.loop:
    hlt ; If interrupted, just go back to halting
    jmp .loop

load_kernel_from_disk:
    pusha
    push ds
    push es
    sub sp, 0x12
    mov di, sp
    ; Disk Address Packet
    mov byte  [ss:di + 0x00], 0x10 ; Size of the packet
    mov byte  [ss:di + 0x01], 0x0  ; Always 0
    mov word  [ss:di + 0x02], 0x0 ; Number of sectors to transfer
    mov word  [ss:di + 0x04], 0x000 ; Destination segment
    mov word  [ss:di + 0x06], 0x800 ; Destination offset
    mov dword [ss:di + 0x08], KERNEL_FIRST_SECTOR ; LBA of the sector to read from disk
    mov dword [ss:di + 0x0c], 0x0 ; Upper bits of the sector to read from disk
    ; Stack Variables
    mov word  [ss:di + 0x10], KERNEL_SECTOR_COUNT ; Remaining number of sectors to transfer
.read_batch:
    ; Calculate the batch size as the minimum between the remaining sector count and 64
    mov ax, [ss:di + 0x10]
    cmp ax, 64
    jbe .under_64
    mov ax, 64
.under_64:
    cmp ax, 0
    jbe .done
    ; Adjust the sector count variables
    mov word [ss:di + 0x02], ax
    sub word [ss:di + 0x10], ax
    ; Read a batch of sectors into memory
    mov dl, [BOOT_DRIVE] ; Source drive identifier
    mov ax, ss
    mov ds, ax ; Read the DAP from the stack segment
    mov si, di ; Address of the disk address packet
    mov ah, 0x42 ; Extended Read Mode
    int 0x13
    jc .error ; If the carry bit is set, the loading has failed
    ; Adjust the target offset and source sector based on the number of sectors that were read
    mov ax, [ss:di + 0x02]
    add word [ss:di + 0x08], ax
    shl ax, 5
    add word [ss:di + 0x06], ax
    jmp .read_batch
.done:
    xor ax, ax
    add sp, 0x12
    pop es
    pop ds
    popa
    ret
.error:
    call halt

invoke_kernel:
    lgdt [gdt_descriptor]
    ; Enable protected mode
    mov eax, cr0
    or eax, 0x1
    mov cr0, eax
    jmp CODE_SEGMENT:.init_32bit

[bits 32]
.init_32bit:
    ; Update segment registers to point at the allocated segments
    mov ax, DATA_SEGMENT
    mov ds, ax
    mov ss, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
.call_kernel_entry_point:
    mov ebp, STACK_POINTER
    mov esp, ebp
    ; Set up the Boot_Loader_Info struct on the stack. Careful: The `kernel_main` function needs to copy this struct!
    sub esp, 0x10
    mov al, [BOOT_DRIVE]
    mov [esp + 0x0], al
    mov dword [esp + 0x4], dword VGA_DISPLAY_MODE
    mov eax, dword [DYNAMIC_MEMORY_REGION_LOW]
    mov dword [esp + 0x8], eax
    mov eax, dword [DYNAMIC_MEMORY_REGION_HIGH]
    mov dword [esp + 0xc], eax
    call 0x8000 ; Hardcoded address into which load_kernel_from_disk has written
    call halt ; We don't expect the kernel to ever return, but just to be sure...
[bits 16]

; ----------------------------------------------------------------------------------------------------------------
; Global Descriptor Table
; ----------------------------------------------------------------------------------------------------------------
gdt_start:
    dq 0x0

gdt_code:
    dw 0xffff    ; Segment length, bits 0-15
    dw 0x0       ; Segment base, bits 0-15
    db 0x0       ; Segment base, bits 16-23
    db 10011010b ; Flags (8 bits)
    db 11001111b ; Flags (4 bits) + Segment length, bits 16-19
    db 0x0       ; Segment Base, bits 24-31

gdt_data:
    dw 0xffff    ; Segment length, bits 0-15
    dw 0x0       ; Segment base, bits 0-15
    db 0x0       ; Segment base, bits 16-23
    db 10010010b ; Flags (8 bits)
    db 11001111b ; Flags (4 bits) + Segment length, bits 16-19
    db 0x0       ; Segment base, bits 24-31

gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1 ; Size (16 bit)
    dd gdt_start ; Address (32 bit)

CODE_SEGMENT equ gdt_code - gdt_start
DATA_SEGMENT equ gdt_data - gdt_start

; ----------------------------------------------------------------------------------------------------------------
; Data Declarations
; ----------------------------------------------------------------------------------------------------------------
STACK_POINTER equ 0x90000 ; Set up the stack pointer below the VGA/firmware aperture
KERNEL_FIRST_SECTOR equ 0x1 ; The first segment is the boot loader, the second one starts the kernel
VGA_DISPLAY_MODE equ 0x2 ; According to https://www.ctyme.com/intr/rb-0069.htm#Table10
DYNAMIC_MEMORY_REGION_LOW  dd 0x0
DYNAMIC_MEMORY_REGION_HIGH dd 0x0
BOOT_DRIVE db 0
times 510 - ($ - $$) db 0 ; Align the entire boot loader binary to 510 bytes
dw 0xaa55 ; Magic number at the end identifying this as a boot loader program and aligning the entire binary to 512 bytes
