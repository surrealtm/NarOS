#!/bin/bash

set -e

BUILD_START=$(date +%s%N)

# ----------------------------------------------------------------------------------------------------------------
# Common Variables
# ----------------------------------------------------------------------------------------------------------------
INCLUDE_DIR=include/
SOURCE_DIR=src/
BUILD_DIR=build/kernel/
IMAGE_NAME=naros.bin
RUN_QEMU=false
DEBUG_QEMU=false
CHECK_HEADERS=false
COMPILER="clang"
ASSEMBLER="nasm"

# ----------------------------------------------------------------------------------------------------------------
# Argument Parsing
# ----------------------------------------------------------------------------------------------------------------
print_help() {
    cat <<EOF
Usage: $0 [OPTIONS]

Build the NarOS kernel image.

Options:
  --run            Run the built image with QEMU
  --debug          Debug the built image with GDB and QEMU
  --usb-keyboard   Attach a USB keyboard to QEMU (with --run or --debug)
  --check-headers  Check that every header is self-contained
  --gcc            Build using GCC
  --clang          Build using Clang (default)
  --help           Display this help and exit
EOF
}

for ARGUMENT in "$@"; do
    case "${ARGUMENT}" in
    --run)
        RUN_QEMU=true
        ;;

    --debug)
        DEBUG_QEMU=true
        ;;

    --check-headers)
        CHECK_HEADERS=true
        ;;

    --gcc)
        COMPILER="gcc"
        ;;

    --clang)
        COMPILER="clang"
        ;;

    --help)
        print_help
        exit 0
        ;;

    *)
        echo " -- Unknown Build Argument '${ARGUMENT}'" >&2
        echo >&2
        print_help >&2
        exit 1
        ;;
    esac
done

# ----------------------------------------------------------------------------------------------------------------
# Build Environment Parsing
# ----------------------------------------------------------------------------------------------------------------

BUILD_COMMIT=$(git rev-parse --short HEAD)
if [[ -n "$(git status --porcelain)" ]]; then
    BUILD_COMMIT=${BUILD_COMMIT}"+"
fi
BUILD_TAG=$(git describe --tags --abbrev=0 2>/dev/null || true)
BUILD_TIMESTAMP=$(date)

echo "Building: Commit = '${BUILD_COMMIT}', Tag = '${BUILD_TAG}', Date = '${BUILD_TIMESTAMP}'"

# ----------------------------------------------------------------------------------------------------------------
# Log Build Configuration
# ----------------------------------------------------------------------------------------------------------------
if [[ ${DEBUG_QEMU} == true ]]; then
    echo "Debugging with QEMU..."
elif [[ ${RUN_QEMU} == true ]]; then
    echo "Running with QEMU..."
else
    echo "Making release build..."
fi

echo "Using C Compiler: ${COMPILER}"

# ----------------------------------------------------------------------------------------------------------------
# Prepare Build
# ----------------------------------------------------------------------------------------------------------------
mkdir -p ${BUILD_DIR}

# ----------------------------------------------------------------------------------------------------------------
# Compilation Helpers
# ----------------------------------------------------------------------------------------------------------------
object_file_path() {
    local source="$1"
    local name="${source}"
    name="${name//\//_}"
    name="${name}.o"
    printf '%s%s\n' "${BUILD_DIR}" "${name}"
}

# ----------------------------------------------------------------------------------------------------------------
# Build the Kernel
# ----------------------------------------------------------------------------------------------------------------
KERNEL_ASSEMBLER_OPTIONS=(-f elf)
KERNEL_COMPILER_OPTIONS=(
    -std=c99
    -pedantic
    -Wall
    -Wextra
    -Werror
    -m32
    -mno-sse
    -mno-sse2
    -mno-mmx
    -ffreestanding
    -fno-stack-protector
    -fno-pie
    -fno-pic
    -fno-builtin
    -I${INCLUDE_DIR}
    -I${SOURCE_DIR}
    "-DKERNEL_BUILD_COMMIT=\"${BUILD_COMMIT}\""
    "-DKERNEL_BUILD_TAG=\"${BUILD_TAG}\""
    "-DKERNEL_BUILD_TIMESTAMP=\"${BUILD_TIMESTAMP}\""
)
KERNEL_LINKER_OPTIONS=(
    -m elf_i386
    -nostdlib
    -T linker.ld
    -e kernel_main
)

if [[ ${DEBUG_QEMU} == true ]]; then
    KERNEL_COMPILER_OPTIONS+=(-g -O0 -DENABLE_SANITY_CHECKS=1)
else
    KERNEL_COMPILER_OPTIONS+=(-O3)
fi

echo " + Compiling the kernel with options: ${KERNEL_COMPILER_OPTIONS[@]}"

KERNEL_C_SOURCE_FILES=(
    "acpi/acpi.c"
    "alloc/alloc.c"
    "base/base.c"
    "block_device/block_device.c"
    "ctrl/ctrl.c"
    "display/display.c"
    "entry_point/entry_point.c"
    "file/file_mount.c"
    "file/file_node.c"
    "file/naros_file_system.c"
    "hci/hci.c"
    "hci/uhci.c"
    "hci/xhci.c"
    "input/input.c"
    "interrupt/interrupt.c"
    "math/math.c"
    "output/output.c"
    "output/print.c"
    "pci/pci.c"
    "port/port.c"
    "terminal/command_dispatch.c"
    "terminal/terminal.c"
    "terminal/text_input.c"
    "usb/hid.c"
    "usb/usb.c"
    "usb/scsi.c"
)

KERNEL_ASM_SOURCE_FILES=(
    "entry_point/entry_point.asm"
    "interrupt/interrupt.asm"
)

KERNEL_OBJECT_FILES=""

for FILEPATH in "${KERNEL_ASM_SOURCE_FILES[@]}"; do
    OBJECT_FILE=$(object_file_path ${FILEPATH})
    ${ASSEMBLER} "${KERNEL_ASSEMBLER_OPTIONS[@]}" ${SOURCE_DIR}${FILEPATH} -o ${OBJECT_FILE}
    KERNEL_OBJECT_FILES="${KERNEL_OBJECT_FILES} ${OBJECT_FILE}"
done

for FILEPATH in "${KERNEL_C_SOURCE_FILES[@]}"; do
    OBJECT_FILE=$(object_file_path ${FILEPATH})
    ${COMPILER} "${KERNEL_COMPILER_OPTIONS[@]}" ${SOURCE_DIR}${FILEPATH} -c -o ${OBJECT_FILE}
    KERNEL_OBJECT_FILES="${KERNEL_OBJECT_FILES} ${OBJECT_FILE}"
done

ld "${KERNEL_LINKER_OPTIONS[@]}" ${KERNEL_OBJECT_FILES} -o ${BUILD_DIR}kernel.elf # This elf file is used for debugging
objcopy -O binary ${BUILD_DIR}kernel.elf ${BUILD_DIR}kernel.bin

# ----------------------------------------------------------------------------------------------------------------
# Build the Boot Loader
# ----------------------------------------------------------------------------------------------------------------
BOOT_LOADER_ASSEMBLER_OPTIONS="-f bin"
KERNEL_SIZE_IN_BYTES=$(wc -c <"${BUILD_DIR}kernel.bin")
KERNEL_SECTOR_COUNT=$(((KERNEL_SIZE_IN_BYTES + 511) / 512))

echo " + Compiling the boot loader with options: ${BOOT_LOADER_ASSEMBLER_OPTIONS}"
echo "   + Kernel is ${KERNEL_SIZE_IN_BYTES} bytes large and occupies ${KERNEL_SECTOR_COUNT} sectors..."
${ASSEMBLER} ${SOURCE_DIR}boot_loader/boot_loader.asm ${BOOT_LOADER_ASSEMBLER_OPTIONS} "-DKERNEL_SECTOR_COUNT=${KERNEL_SECTOR_COUNT}" -o ${BUILD_DIR}boot_loader.bin

# ----------------------------------------------------------------------------------------------------------------
# Assemble Final Image
# ----------------------------------------------------------------------------------------------------------------
echo " + Assembling the final image ${BUILD_DIR}${IMAGE_NAME}"
cat ${BUILD_DIR}boot_loader.bin ${BUILD_DIR}kernel.bin >${BUILD_DIR}${IMAGE_NAME}

# ----------------------------------------------------------------------------------------------------------------
# Report Metrics
# ----------------------------------------------------------------------------------------------------------------
BUILD_END=$(date +%s%N)
BUILD_DURATION=$((BUILD_END - BUILD_START))
echo "Build took $((BUILD_DURATION / 1000000)) ms."

# ----------------------------------------------------------------------------------------------------------------
# Quality Checks
# ----------------------------------------------------------------------------------------------------------------
if [[ ${CHECK_HEADERS} == true ]]; then
    echo " + Checking the individual headers"
    while IFS= read -r -d '' HEADER; do
        printf '#include "%s"\n' "${HEADER}" |
            "${COMPILER}" ${KERNEL_COMPILER_OPTIONS} "-I${INCLUDE_DIR}" -x c -fsyntax-only -
    done < <(find "${INCLUDE_DIR}" -type f -name "*.h" -print0)
fi

# ----------------------------------------------------------------------------------------------------------------
# USB Devices for QEMU
# ----------------------------------------------------------------------------------------------------------------
QEMU_USB_PARAMETERS=""
if [[ ${DEBUG_QEMU} == true || ${RUN_QEMU} == true ]]; then
    HOST_PATH="/tmp/qemu_usb_drive.img"

    echo " + Preparing the fake USB drive for QEMU under ${HOST_PATH}..."

    # Create the UHCI and XHCI controllers
    QEMU_USB_PARAMETERS+=" -device piix3-usb-uhci,id=uhci -device qemu-xhci,id=xhci"

    # Create a temporary file that QEMU can mount as the disk content
    if [ ! -f "${HOST_PATH}" ]; then
        echo "   + Creating a new host mount..."
        dd if=/dev/zero of=${HOST_PATH} bs=1M count=16 >/dev/null 2>&1
    fi
    QEMU_USB_PARAMETERS+=" -drive file=${HOST_PATH},format=raw,if=none,id=usbdisk -device usb-storage,drive=usbdisk"

    # Mount a virtual keyboard through USB
    QEMU_USB_PARAMETERS+=" -device usb-kbd,bus=xhci.0"
fi

# ----------------------------------------------------------------------------------------------------------------
# Launch QEMU
# ----------------------------------------------------------------------------------------------------------------
QEMU_MEMORY_CAPACITY="16m"
QEMU_PARAMETERS="-m ${QEMU_MEMORY_CAPACITY} -drive format=raw,file=${BUILD_DIR}${IMAGE_NAME} ${QEMU_USB_PARAMETERS} -monitor stdio"

if [[ ${DEBUG_QEMU} == true ]]; then
    echo " + Launching QEMU debugging..."

    if [[ -z $TERMINAL ]]; then
        echo " !!! The \$TERMINAL environment variable is not set on this machine !!!"
        exit 1
    fi

    $TERMINAL -e gdb \
        -ex "set confirm off" \
        -ex "file ${BUILD_DIR}kernel.elf" \
        -ex "target remote localhost:1234" &
    qemu-system-i386 ${QEMU_PARAMETERS} -S -s -d int,cpu_reset -no-reboot
elif [[ ${RUN_QEMU} == true ]]; then
    echo " + Launching QEMU run..."
    qemu-system-i386 ${QEMU_PARAMETERS}
fi
