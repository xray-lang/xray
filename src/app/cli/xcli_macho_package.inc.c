/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_macho_package.inc.c - Admission of immutable typed Mach-O text
 */
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

typedef struct PackageMachImage {
    const uint8_t *bytes;
    size_t length, commands_end;
    struct segment_command_64 code, linkedit;
    struct section_64 text;
    struct symtab_command symbols;
    struct dyld_info_command binding;
    bool no_dynamic_symbols, system, platform;
} PackageMachImage;

static bool image_span(uint64_t size, uint64_t offset, uint64_t width) {
    return offset <= size && width <= size - offset;
}

static bool linkedit_span(const PackageMachImage *image, uint64_t offset, uint64_t size) {
    return offset >= image->linkedit.fileoff &&
        image_span(image->linkedit.filesize, offset - image->linkedit.fileoff, size);
}

static bool image_segment(PackageMachImage *image, const uint8_t *bytes, uint32_t size) {
    struct segment_command_64 segment;
    if (size < sizeof(segment)) return false;
    memcpy(&segment, bytes, sizeof(segment));
    if (!image_span(image->length, segment.fileoff, segment.filesize) ||
        segment.filesize > segment.vmsize || segment.fileoff != segment.vmaddr || segment.flags)
        return false;
    if (!memcmp(segment.segname, (const char[16]){"__LINKEDIT"}, 16)) {
        if (image->linkedit.cmd || size != sizeof(segment) || segment.nsects ||
            segment.initprot != VM_PROT_READ || segment.maxprot != VM_PROT_READ) return false;
        image->linkedit = segment;
        return true;
    }
    struct section_64 text;
    const int execute = VM_PROT_READ | VM_PROT_EXECUTE;
    if (image->code.cmd || memcmp(segment.segname, (const char[16]){"__TEXT"}, 16) ||
        segment.initprot != execute || segment.maxprot != execute || segment.fileoff ||
        segment.nsects != 1 || size != sizeof(segment) + sizeof(text)) return false;
    memcpy(&text, bytes + sizeof(segment), sizeof(text));
    if (memcmp(text.sectname, (const char[16]){"__text"}, 16) ||
        memcmp(text.segname, (const char[16]){"__TEXT"}, 16) || text.offset < image->commands_end ||
        text.addr != text.offset || !text.size || text.addr % 4 || text.size % 4 ||
        !image_span(segment.filesize, text.offset, text.size) || text.reloff || text.nreloc ||
        text.flags != (S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) return false;
    image->code = segment;
    image->text = text;
    return true;
}

static bool image_symbols(PackageMachImage *image, const uint8_t *bytes, uint32_t size, uint32_t command) {
    if (command == LC_SYMTAB) {
        if (image->symbols.cmd || size != sizeof(image->symbols)) return false;
        memcpy(&image->symbols, bytes, sizeof(image->symbols));
        return image->symbols.nsyms && image->symbols.strsize;
    }
    struct dysymtab_command symbols;
    if (image->no_dynamic_symbols || size != sizeof(symbols)) return false;
    memcpy(&symbols, bytes, sizeof(symbols));
    image->no_dynamic_symbols = !symbols.nundefsym && !symbols.nindirectsyms &&
        !symbols.nextrel && !symbols.nlocrel && !symbols.ntoc &&
        !symbols.nmodtab && !symbols.nextrefsyms;
    return image->no_dynamic_symbols;
}

static bool image_system_command(PackageMachImage *image, const uint8_t *bytes, uint32_t size) {
    static const char expected[] = "/usr/lib/libSystem.B.dylib";
    struct dylib_command dependency;
    if (image->system || size < sizeof(dependency)) return false;
    memcpy(&dependency, bytes, sizeof(dependency));
    uint32_t name = dependency.dylib.name.offset;
    image->system = name >= sizeof(dependency) && image_span(size, name, sizeof(expected)) &&
        !memcmp(bytes + name, expected, sizeof(expected));
    return image->system;
}

static bool image_platform_command(PackageMachImage *image, const uint8_t *bytes, struct load_command command) {
    if (image->platform) return false;
    if (command.cmd == LC_VERSION_MIN_MACOSX) {
        image->platform = command.cmdsize == sizeof(struct version_min_command);
    } else {
        struct build_version_command version;
        if (command.cmdsize < sizeof(version)) return false;
        memcpy(&version, bytes, sizeof(version));
        image->platform = version.platform == PLATFORM_MACOS && command.cmdsize ==
            sizeof(version) + (uint64_t)version.ntools * sizeof(struct build_tool_version);
    }
    return image->platform;
}

static bool image_command(PackageMachImage *image, const uint8_t *bytes, struct load_command command) {
    switch (command.cmd) {
    case LC_SEGMENT_64:
        return image_segment(image, bytes, command.cmdsize);
    case LC_SYMTAB:
    case LC_DYSYMTAB:
        return image_symbols(image, bytes, command.cmdsize, command.cmd);
    case LC_LOAD_DYLIB:
        return image_system_command(image, bytes, command.cmdsize);
    case LC_DYLD_INFO_ONLY:
        if (image->binding.cmd || command.cmdsize != sizeof(image->binding)) return false;
        memcpy(&image->binding, bytes, sizeof(image->binding));
        return !image->binding.rebase_size && !image->binding.bind_size &&
            !image->binding.weak_bind_size && !image->binding.lazy_bind_size;
    case LC_UUID:
        return command.cmdsize == sizeof(struct uuid_command);
    case LC_BUILD_VERSION:
    case LC_VERSION_MIN_MACOSX:
        return image_platform_command(image, bytes, command);
    case LC_SOURCE_VERSION:
        return command.cmdsize == sizeof(struct source_version_command);
    case LC_FUNCTION_STARTS:
    case LC_DATA_IN_CODE:
    case LC_CODE_SIGNATURE:
        return command.cmdsize == sizeof(struct linkedit_data_command);
    default:
        return false;
    }
}

static bool image_verify(PackageMachImage *image) {
    struct mach_header_64 header;
    if (image->length < sizeof(header)) return false;
    memcpy(&header, image->bytes, sizeof(header));
    const uint32_t flags = MH_NOUNDEFS | MH_DYLDLINK | MH_TWOLEVEL;
    if (header.magic != MH_MAGIC_64 || header.filetype != MH_BUNDLE || header.cputype != CPU_TYPE_ARM64 ||
        header.cpusubtype != CPU_SUBTYPE_ARM64_ALL || header.flags != flags || header.reserved ||
        !image_span(image->length, sizeof(header), header.sizeofcmds) ||
        header.ncmds > header.sizeofcmds / sizeof(struct load_command)) return false;
    image->commands_end = sizeof(header) + header.sizeofcmds;
    size_t position = sizeof(header);
    for (uint32_t i = 0; i < header.ncmds; ++i) {
        struct load_command command;
        if (!image_span(image->commands_end, position, sizeof(command))) return false;
        memcpy(&command, image->bytes + position, sizeof(command));
        if (command.cmdsize < sizeof(command) || command.cmdsize % 8 ||
            !image_span(image->commands_end, position, command.cmdsize) ||
            !image_command(image, image->bytes + position, command)) return false;
        position += command.cmdsize;
    }
    const struct symtab_command *table = &image->symbols;
    return position == image->commands_end && image->code.cmd && image->linkedit.cmd && table->cmd &&
        image->binding.cmd && image->no_dynamic_symbols && image->platform &&
        image->linkedit.fileoff >= image->code.vmsize && image->code.vmsize <= image->length &&
        linkedit_span(image, table->symoff, (uint64_t)table->nsyms * sizeof(struct nlist_64)) &&
        linkedit_span(image, table->stroff, table->strsize);
}

/* Only the checked scalar bridge can be externally visible. Its entry is
 * an aligned instruction in the exact owned executable section. */
static bool image_entry_offset(const PackageMachImage *image, const char *name,
    size_t name_length, size_t *offset) {
    static const char stem[] = "_xrp_call_";
    const size_t prefix = sizeof(stem) - 1;
    const struct symtab_command *table = &image->symbols;
    const char *names = (const char *)image->bytes + table->stroff;
    for (uint32_t i = 0; i < table->nsyms; ++i) {
        struct nlist_64 symbol;
        memcpy(&symbol, image->bytes + table->symoff + (size_t)i * sizeof(symbol), sizeof(symbol));
        if ((symbol.n_type & ~(N_EXT | N_PEXT)) != N_SECT || symbol.n_sect != 1) return false;
        if (!(symbol.n_type & N_EXT)) continue;
        uint32_t index = symbol.n_un.n_strx;
        if (*offset || symbol.n_type != (N_SECT | N_EXT) || symbol.n_desc ||
            !image_span(table->strsize, index, prefix + name_length + 1) ||
            memcmp(names + index, stem, prefix) || memcmp(names + index + prefix, name, name_length) ||
            names[index + prefix + name_length] || symbol.n_value < image->text.addr ||
            !image_span(image->text.size, symbol.n_value - image->text.addr, 4) || symbol.n_value % 4)
            return false;
        *offset = (size_t)symbol.n_value;
    }
    return *offset != 0;
}

static bool native_package_image_text(const uint8_t *bytes, size_t size, const char *name,
    XrCliVmImageText *text) {
    PackageMachImage image = {.bytes = bytes, .length = size};
    size_t entry = 0;
    if (!image_verify(&image) || !image_entry_offset(&image, name, strlen(name), &entry)) return false;
    *text = (XrCliVmImageText){(size_t)image.code.vmsize, image.text.offset, (size_t)image.text.size, entry};
    return true;
}
