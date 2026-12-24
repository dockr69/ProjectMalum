/* The subset of UEFI 2.x (AArch64) types used by the Q8B loader. Layouts follow the UEFI
 * Specification 2.10; unused table slots are kept as opaque pointers so later members stay at
 * their specified offsets. */
#ifndef MALUM_Q8B_EFI_H
#define MALUM_Q8B_EFI_H

#include <stdint.h>

typedef uint64_t efi_status;
typedef void *efi_handle;
typedef uint16_t char16;

#define EFI_SUCCESS 0ULL
#define EFI_ERR(n) (0x8000000000000000ULL | (n))
#define EFI_LOAD_ERROR EFI_ERR(1)
#define EFI_INVALID_PARAMETER EFI_ERR(2)
#define EFI_UNSUPPORTED EFI_ERR(3)
#define EFI_BUFFER_TOO_SMALL EFI_ERR(5)
#define EFI_NOT_FOUND EFI_ERR(14)
#define EFI_ABORTED EFI_ERR(21)

typedef struct {
    uint32_t d1;
    uint16_t d2, d3;
    uint8_t d4[8];
} efi_guid;

typedef struct {
    uint64_t signature;
    uint32_t revision, header_size, crc32, reserved;
} efi_table_header;

enum {
    EFI_LOADER_CODE = 1,
    EFI_LOADER_DATA = 2,
    EFI_CONVENTIONAL_MEMORY = 7,
};
enum { EFI_ALLOCATE_ANY_PAGES = 0, EFI_ALLOCATE_MAX_ADDRESS = 1, EFI_ALLOCATE_ADDRESS = 2 };

typedef struct {
    uint32_t type;
    uint32_t pad;
    uint64_t physical_start;
    uint64_t virtual_start;
    uint64_t number_of_pages;
    uint64_t attribute;
} efi_memory_descriptor;

typedef struct efi_simple_text_output {
    void *reset;
    efi_status (*output_string)(struct efi_simple_text_output *self, const char16 *s);
} efi_simple_text_output;

typedef struct {
    efi_table_header hdr;
    void *raise_tpl, *restore_tpl;
    efi_status (*allocate_pages)(uint32_t type, uint32_t memory_type, uint64_t pages, uint64_t *memory);
    efi_status (*free_pages)(uint64_t memory, uint64_t pages);
    efi_status (*get_memory_map)(uint64_t *map_size, efi_memory_descriptor *map, uint64_t *map_key,
                                 uint64_t *descriptor_size, uint32_t *descriptor_version);
    efi_status (*allocate_pool)(uint32_t pool_type, uint64_t size, void **buffer);
    efi_status (*free_pool)(void *buffer);
    void *create_event, *set_timer, *wait_for_event, *signal_event, *close_event, *check_event;
    void *install_protocol_interface, *reinstall_protocol_interface, *uninstall_protocol_interface;
    efi_status (*handle_protocol)(efi_handle handle, const efi_guid *protocol, void **interface);
    void *reserved, *register_protocol_notify, *locate_handle, *locate_device_path;
    efi_status (*install_configuration_table)(const efi_guid *guid, void *table);
    efi_status (*load_image)(uint8_t boot_policy, efi_handle parent, void *device_path, void *source,
                             uint64_t source_size, efi_handle *image);
    efi_status (*start_image)(efi_handle image, uint64_t *exit_data_size, char16 **exit_data);
    void *exit;
    efi_status (*unload_image)(efi_handle image);
    efi_status (*exit_boot_services)(efi_handle image, uint64_t map_key);
    void *get_next_monotonic_count;
    efi_status (*stall)(uint64_t microseconds);
    efi_status (*set_watchdog_timer)(uint64_t timeout, uint64_t code, uint64_t data_size, char16 *data);
    void *connect_controller, *disconnect_controller;
    void *open_protocol, *close_protocol, *open_protocol_information;
    void *protocols_per_handle;
    efi_status (*locate_handle_buffer)(uint32_t search_type, const efi_guid *protocol, void *search_key,
                                       uint64_t *handle_count, efi_handle **handles);
    efi_status (*locate_protocol)(const efi_guid *protocol, void *registration, void **interface);
} efi_boot_services;

enum { EFI_LOCATE_BY_PROTOCOL = 2 };

/* EFI_PCI_IO_PROTOCOL (UEFI 2.x; member order from edk2 MdePkg/Include/Protocol/PciIo.h). */
enum { EFI_PCI_IO_WIDTH_UINT32 = 2 };
enum { EFI_PCI_IO_ATTRIBUTE_OPERATION_ENABLE = 2 };
#define EFI_PCI_IO_ATTRIBUTE_MEMORY 0x0200ULL
#define EFI_PCI_IO_ATTRIBUTE_BUS_MASTER 0x0400ULL
typedef struct efi_pci_io efi_pci_io;
typedef efi_status (*efi_pci_io_config)(efi_pci_io *self, uint32_t width, uint32_t offset, uint64_t count,
                                        void *buffer);
struct efi_pci_io {
    void *poll_mem, *poll_io;
    efi_status (*mem_read)(efi_pci_io *self, uint32_t width, uint8_t bar_index, uint64_t offset, uint64_t count,
                           void *buffer);
    void *mem_write, *io_read, *io_write;
    efi_pci_io_config pci_read, pci_write;
    void *copy_mem, *map, *unmap, *allocate_buffer, *free_buffer, *flush;
    efi_status (*get_location)(efi_pci_io *self, uint64_t *segment, uint64_t *bus, uint64_t *device,
                               uint64_t *function);
    efi_status (*attributes)(efi_pci_io *self, uint32_t operation, uint64_t attributes, uint64_t *result);
    /* *resources: ACPI QWORD address space descriptors ending in an end tag, from the pool (caller frees).
     * Per UEFI 2.7 AddrRangeMin is the host (CPU) address: device address - AddrTranslationOffset. */
    efi_status (*get_bar_attributes)(efi_pci_io *self, uint8_t bar_index, uint64_t *supports, void **resources);
    void *set_bar_attributes;
    uint64_t rom_size;
    void *rom_image;
};

typedef struct {
    efi_guid vendor_guid;
    void *vendor_table;
} efi_configuration_table;

typedef struct {
    efi_table_header hdr;
    char16 *firmware_vendor;
    uint32_t firmware_revision;
    efi_handle console_in_handle;
    void *con_in;
    efi_handle console_out_handle;
    efi_simple_text_output *con_out;
    efi_handle standard_error_handle;
    void *std_err;
    void *runtime_services;
    efi_boot_services *boot_services;
    uint64_t number_of_table_entries;
    efi_configuration_table *configuration_table;
} efi_system_table;

typedef struct {
    uint32_t revision;
    efi_handle parent_handle;
    efi_system_table *system_table;
    efi_handle device_handle;
    void *file_path;
    void *reserved;
    uint32_t load_options_size;
    void *load_options;
    void *image_base;
    uint64_t image_size;
} efi_loaded_image;

#define EFI_FILE_MODE_READ 0x1ULL
#define EFI_FILE_MODE_WRITE 0x2ULL
#define EFI_FILE_MODE_CREATE 0x8000000000000000ULL

typedef struct efi_file {
    uint64_t revision;
    efi_status (*open)(struct efi_file *self, struct efi_file **out, const char16 *name, uint64_t mode,
                       uint64_t attributes);
    efi_status (*close)(struct efi_file *self);
    efi_status (*delete_file)(struct efi_file *self);
    efi_status (*read)(struct efi_file *self, uint64_t *size, void *buffer);
    efi_status (*write)(struct efi_file *self, uint64_t *size, const void *buffer);
    void *get_position, *set_position;
    efi_status (*get_info)(struct efi_file *self, const efi_guid *type, uint64_t *size, void *buffer);
    void *set_info;
    efi_status (*flush)(struct efi_file *self);
} efi_file;

typedef struct {
    uint64_t size;
    uint64_t file_size;
    uint64_t physical_size;
    uint8_t times[48]; /* create, last access, modification (EFI_TIME each) */
    uint64_t attribute;
    char16 file_name[];
} efi_file_info;

typedef struct efi_simple_file_system {
    uint64_t revision;
    efi_status (*open_volume)(struct efi_simple_file_system *self, efi_file **root);
} efi_simple_file_system;

enum {
    EFI_PIXEL_RGBX_8BPC = 0,
    EFI_PIXEL_BGRX_8BPC = 1,
    EFI_PIXEL_BIT_MASK = 2,
    EFI_PIXEL_BLT_ONLY = 3,
};

typedef struct {
    uint32_t version;
    uint32_t horizontal_resolution;
    uint32_t vertical_resolution;
    uint32_t pixel_format;
    uint32_t pixel_mask[4];
    uint32_t pixels_per_scan_line;
} efi_gop_mode_info;

typedef struct {
    uint32_t max_mode;
    uint32_t mode;
    efi_gop_mode_info *info;
    uint64_t size_of_info;
    uint64_t frame_buffer_base;
    uint64_t frame_buffer_size;
} efi_gop_mode;

typedef struct efi_gop {
    efi_status (*query_mode)(struct efi_gop *self, uint32_t number, uint64_t *size, efi_gop_mode_info **info);
    efi_status (*set_mode)(struct efi_gop *self, uint32_t number);
    /* operation 0 = EfiBltVideoFill with the one pixel at `buffer` */
    efi_status (*blt)(struct efi_gop *self, void *buffer, uint32_t operation, uint64_t sx, uint64_t sy, uint64_t dx,
                      uint64_t dy, uint64_t width, uint64_t height, uint64_t delta);
    efi_gop_mode *mode;
} efi_gop;

#endif
