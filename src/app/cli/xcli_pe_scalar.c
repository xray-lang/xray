/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_pe_scalar.c - Exact file-backed text for an AMD64 scalar bridge
 */
#include "xcli_pe_scalar.h"
#include <string.h>

enum {
    PE_AMD64 = 0x8664, PE_PLUS = 0x20b, PE_OPTIONAL = 240, PE_SECTION = 40,
    COFF_HEADER = 20, COFF_SYMBOL = 18, PE_DEBUG_RECORD = 28,
    PE_MAX_SECTIONS = 64, PE_MAX_BYTES = 16 * 1024 * 1024,
    PE_CODE = 0x20, PE_DATA = 0x40, PE_EXECUTE = 0x20000000, PE_READ = 0x40000000,
};

typedef struct PeSection {
    const uint8_t *header;
    size_t rva, size, raw, raw_size;
    uint32_t flags;
} PeSection;

static bool span(size_t size, size_t start, size_t width) {
    return start <= size && width <= size - start;
}

static uint16_t u16(const uint8_t *bytes) {
    return (uint16_t)(bytes[0] | ((uint16_t)bytes[1] << 8));
}

static uint32_t u32(const uint8_t *bytes) {
    return (uint32_t)u16(bytes) | ((uint32_t)u16(bytes + 2) << 16);
}

static PeSection section(const uint8_t *header) {
    return (PeSection){header, u32(header + 12), u32(header + 8), u32(header + 20),
        u32(header + 16), u32(header + 36)};
}

static bool section_name(PeSection row, const char name[8]) {
    return !memcmp(row.header, name, 8);
}

static bool valid_request(const uint8_t *bytes, size_t size, const char *name, size_t length,
    const XrCliPeTextRange *result) {
    return bytes && size <= PE_MAX_BYTES && name && length && length <= 72 && result;
}

static bool symbol_matches(const uint8_t *symbol, const uint8_t *strings, size_t string_bytes,
    const char *name, size_t name_length) {
    if (!u32(symbol)) {
        size_t offset = u32(symbol + 4);
        return offset >= 4 && span(string_bytes, offset, name_length + 1) &&
            !memcmp(strings + offset, name, name_length) && !strings[offset + name_length];
    }
    return name_length <= 8 && !memcmp(symbol, name, name_length) &&
        (name_length == 8 || !symbol[name_length]);
}

static bool coff_entry(const uint8_t *symbols, size_t count, const uint8_t *strings, size_t string_bytes,
    const char *name, size_t name_length, uint16_t section_count, uint16_t *entry) {
    size_t index = 0;
    while (index < count) {
        const uint8_t *symbol = symbols + index * COFF_SYMBOL;
        uint8_t storage = symbol[16], auxiliary_count = symbol[17];
        if (!span(count, index + 1, auxiliary_count) || storage == 105) return false;
        if (storage == 2) {
            uint16_t section_index = u16(symbol + 12);
            if (*entry || !section_index || section_index > section_count || u32(symbol + 8) ||
                u16(symbol + 14) != 0x20 || !symbol_matches(symbol, strings, string_bytes, name, name_length))
                return false;
            *entry = section_index;
        }
        index += (size_t)auxiliary_count + 1;
    }
    return *entry != 0;
}

static bool empty_directives(const uint8_t *bytes, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        uint8_t c = bytes[i];
        if (c && c != ' ' && c != '\t' && c != '\r' && c != '\n') return false;
    }
    return true;
}

static bool coff_section(PeSection row, PeSection entry, const uint8_t *bytes,
    size_t table_end, size_t symbols_offset) {
    if (u32(row.header + 24) || u32(row.header + 28) || u32(row.header + 32) || row.flags & 0x01000000u)
        return false;
    if (!row.raw_size) return true;
    if (row.raw < table_end || !span(symbols_offset, row.raw, row.raw_size) || row.flags & 0x80000000u)
        return false;
    if (row.flags & (PE_CODE | PE_EXECUTE)) {
        const uint32_t required = PE_CODE | PE_EXECUTE | PE_READ;
        return (row.flags & required) == required &&
            (section_name(row, ".text\0\0") || section_name(row, ".text$mn")) &&
            row.raw_size == entry.raw_size && !memcmp(bytes + row.raw, bytes + entry.raw, row.raw_size);
    }
    if (section_name(row, ".drectve")) return empty_directives(bytes + row.raw, row.raw_size);
    return section_name(row, ".debug$S") || section_name(row, ".chks64");
}

XR_FUNC bool xr_cli_pe_scalar_coff(const uint8_t *bytes, size_t size,
    const char *name, size_t name_length, XrCliPeTextRange *text) {
    if (!valid_request(bytes, size, name, name_length, text) || !span(size, 0, COFF_HEADER) ||
        u16(bytes) != PE_AMD64 || u16(bytes + 16)) return false;
    uint16_t section_count = u16(bytes + 2);
    size_t table_end = COFF_HEADER + (size_t)section_count * PE_SECTION;
    size_t symbol_offset = u32(bytes + 8), count = u32(bytes + 12);
    if (!section_count || section_count > PE_MAX_SECTIONS || !count || symbol_offset < table_end ||
        symbol_offset > size || count > (size - symbol_offset) / COFF_SYMBOL) return false;
    size_t strings_offset = symbol_offset + count * COFF_SYMBOL;
    if (!span(size, strings_offset, 4)) return false;
    const uint8_t *strings = bytes + strings_offset;
    size_t string_bytes = u32(strings);
    uint16_t entry_index = 0;
    if (string_bytes < 4 || !span(size, strings_offset, string_bytes) ||
        !coff_entry(bytes + symbol_offset, count, strings, string_bytes, name, name_length,
            section_count, &entry_index)) return false;
    const uint8_t *rows = bytes + COFF_HEADER;
    PeSection entry = section(rows + (size_t)(entry_index - 1) * PE_SECTION);
    if (!(entry.flags & PE_CODE) || !entry.raw_size || !span(symbol_offset, entry.raw, entry.raw_size))
        return false;
    for (uint16_t i = 0; i < section_count; ++i) {
        if (!coff_section(section(rows + (size_t)i * PE_SECTION), entry, bytes, table_end, symbol_offset))
            return false;
    }
    *text = (XrCliPeTextRange){entry.raw, entry.raw_size};
    return true;
}

static const uint8_t *rva_span(const uint8_t *bytes, PeSection section, size_t rva, size_t length) {
    if (rva < section.rva || !span(section.size, rva - section.rva, length)) return NULL;
    return bytes + section.raw + (rva - section.rva);
}

static bool pe_debug(const uint8_t *bytes, PeSection data, size_t rva, size_t size) {
    if (!rva && !size) return true;
    if (size != PE_DEBUG_RECORD && size != 2 * PE_DEBUG_RECORD) return false;
    const uint8_t *table = rva_span(bytes, data, rva, size);
    if (!table) return false;
    for (size_t i = 0; i < size; i += PE_DEBUG_RECORD) {
        const uint8_t *row = table + i;
        uint32_t kind = u32(row + 12), width = u32(row + 16), address = u32(row + 20), raw = u32(row + 24);
        /* The only admitted records describe the link and reproducibility. */
        uint32_t expected = i + PE_DEBUG_RECORD == size ? 16u : 13u;
        if (kind != expected || u32(row) || u32(row + 8)) return false;
        if (!width && !address && !raw && kind == 16) continue;
        const uint8_t *payload = rva_span(bytes, data, address, width);
        if (!width || !payload || (size_t)(payload - bytes) != raw ||
            (kind == 16 && (width < 4 || u32(payload) != width - 4))) return false;
    }
    return true;
}

static const uint8_t *export_span(const uint8_t *exports, size_t rva, size_t size,
    size_t address, size_t width) {
    if (address < rva || !span(size, address - rva, width)) return NULL;
    return exports + (address - rva);
}

static bool pe_export(const uint8_t *bytes, PeSection data, size_t rva, size_t size,
    const char *name, size_t name_length, size_t expected_rva) {
    const uint8_t *exports = rva_span(bytes, data, rva, size);
    if (!exports || size < 40 || u32(exports) || u32(exports + 20) != 1 || u32(exports + 24) != 1)
        return false;
    const uint8_t *function = export_span(exports, rva, size, u32(exports + 28), 4);
    const uint8_t *names = export_span(exports, rva, size, u32(exports + 32), 4);
    const uint8_t *ordinal = export_span(exports, rva, size, u32(exports + 36), 2);
    if (!function || !names || !ordinal || u16(ordinal) || u32(function) != expected_rva) return false;
    const uint8_t *symbol = export_span(exports, rva, size, u32(names), name_length + 1);
    return symbol && !memcmp(symbol, name, name_length) && !symbol[name_length];
}

static bool pe_section_geometry(PeSection row, size_t file_size) {
    return !(row.raw % 512) && !(row.raw_size % 512) && !(row.rva % 4096) &&
        row.size && row.size <= row.raw_size && span(file_size, row.raw, row.raw_size) &&
        !u32(row.header + 24) && !u32(row.header + 28) && !u32(row.header + 32);
}

XR_FUNC bool xr_cli_pe_scalar_image(const uint8_t *bytes, size_t size,
    const char *name, size_t name_length, const uint8_t *code, size_t code_length,
    XrCliPeTextRange *text) {
    if (!valid_request(bytes, size, name, name_length, text) || !code || !code_length ||
        size < 64 || bytes[0] != 'M' || bytes[1] != 'Z') return false;
    size_t offset = u32(bytes + 60);
    const size_t width = 4 + COFF_HEADER + PE_OPTIONAL + 2 * PE_SECTION;
    if (offset < 64 || !span(size, offset, width) || memcmp(bytes + offset, "PE\0", 4)) return false;
    const uint8_t *coff = bytes + offset + 4;
    const uint8_t *optional = coff + COFF_HEADER;
    uint16_t flags = u16(coff + 18);
    if (u16(coff) != PE_AMD64 || u16(coff + 2) != 2 || u32(coff + 8) || u32(coff + 12) ||
        u16(coff + 16) != PE_OPTIONAL || (flags & 0x2003u) != 0x2002u || u16(optional) != PE_PLUS ||
        u32(optional + 16) || u32(optional + 32) != 4096 || u32(optional + 36) != 512 ||
        u32(optional + 108) != 16) return false;
    size_t headers = u32(optional + 60);
    PeSection executable = section(optional + PE_OPTIONAL);
    PeSection data = section(optional + PE_OPTIONAL + PE_SECTION);
    if (headers < offset + width || executable.raw < headers || executable.rva < headers ||
        !section_name(executable, ".text\0\0") || !section_name(data, ".rdata\0") ||
        executable.flags != (PE_READ | PE_EXECUTE | PE_CODE) || data.flags != (PE_READ | PE_DATA) ||
        executable.size != code_length || !pe_section_geometry(executable, size) || !pe_section_geometry(data, size) ||
        !span(data.raw, executable.raw, executable.raw_size) || !span(data.rva, executable.rva, executable.size) ||
        memcmp(bytes + executable.raw, code, code_length)) return false;
    const uint8_t *directories = optional + 112;
    for (size_t i = 0; i < 16; ++i) {
        if (i != 0 && i != 6 && (u32(directories + i * 8) || u32(directories + i * 8 + 4))) return false;
    }
    if (!pe_debug(bytes, data, u32(directories + 48), u32(directories + 52)) ||
        !pe_export(bytes, data, u32(directories), u32(directories + 4), name, name_length, executable.rva))
        return false;
    *text = (XrCliPeTextRange){executable.raw, code_length};
    return true;
}
