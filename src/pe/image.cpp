#include "pe/image.h"
#include "core/log.h"

constexpr u32 kDirReloc = 5;

static void set_error(char* err, usize cap, const char* msg) {
    if (err && cap) {
        usize n = strlen(msg);
        if (n >= cap)
            n = cap - 1;
        memcpy(err, msg, n);
        err[n] = 0;
    }
}

bool pe_parse(const void* data, usize size, PeImage* out, char* err, usize err_cap) {
    memset(out, 0, sizeof(*out));
    if (!data || size < sizeof(DosHeader)) {
        set_error(err, err_cap, "file too small for DOS header");
        return false;
    }
    const u8* raw = (const u8*)data;
    const DosHeader* dos = (const DosHeader*)raw;
    if (dos->e_magic != kDosMagic) {
        set_error(err, err_cap, "bad DOS magic");
        return false;
    }
    if (dos->e_lfanew < sizeof(DosHeader) || (usize)dos->e_lfanew > size ||
        size - (usize)dos->e_lfanew < 4 + sizeof(FileHeader)) {
        set_error(err, err_cap, "e_lfanew out of range");
        return false;
    }
    const u32 nt = dos->e_lfanew;
    if (*(const u32*)(raw + nt) != kNtSignature) {
        set_error(err, err_cap, "bad NT signature");
        return false;
    }
    const FileHeader* fh = (const FileHeader*)(raw + nt + 4);
    if (fh->Machine != kMachineI386) {
        set_error(err, err_cap, "not an i386 PE");
        return false;
    }
    if (fh->NumberOfSections == 0 || fh->NumberOfSections > 96) {
        set_error(err, err_cap, "invalid section count");
        return false;
    }
    const usize opt_off = (usize)nt + 4 + sizeof(FileHeader);
    if (fh->SizeOfOptionalHeader < 0x60 || fh->SizeOfOptionalHeader > size - opt_off) {
        set_error(err, err_cap, "optional header out of range");
        return false;
    }
    const OptionalHeader32* opt = (const OptionalHeader32*)(raw + opt_off);
    if (opt->Magic != kPe32Magic) {
        set_error(err, err_cap, "not PE32");
        return false;
    }
    u32 dirs_present = opt->NumberOfRvaAndSizes < 16 ? opt->NumberOfRvaAndSizes : 16;
    if (fh->SizeOfOptionalHeader < 0x60 + dirs_present * sizeof(DataDirectory)) {
        set_error(err, err_cap, "truncated optional header");
        return false;
    }
    const usize sec_off = opt_off + fh->SizeOfOptionalHeader;
    if ((usize)fh->NumberOfSections * sizeof(SectionHeader) > size - sec_off) {
        set_error(err, err_cap, "section table out of range");
        return false;
    }
    const SectionHeader* sections = (const SectionHeader*)(raw + sec_off);

    out->raw = raw;
    out->raw_size = size;
    out->dos = dos;
    out->file = fh;
    out->opt = opt;
    out->sections = sections;
    out->section_count = fh->NumberOfSections;
    out->image_base = opt->ImageBase;
    out->entry_rva = opt->AddressOfEntryPoint;
    out->is_dll = (fh->Characteristics & 0x2000) != 0;

    u32 max_end = opt->SizeOfHeaders;
    for (u32 i = 0; i < out->section_count; i++) {
        const SectionHeader* s = &sections[i];
        u32 vsize = s->VirtualSize ? s->VirtualSize : s->SizeOfRawData;
        u64 end64 = (u64)s->VirtualAddress + vsize;
        if (end64 > 0xffffffffu) {
            set_error(err, err_cap, "section virtual range overflow");
            return false;
        }
        u32 end = (u32)end64;
        if (end > max_end)
            max_end = end;
    }
    out->image_size = opt->SizeOfImage ? opt->SizeOfImage : max_end;
    out->headers_size = opt->SizeOfHeaders ? opt->SizeOfHeaders : 0x400;
    if (out->headers_size > out->image_size)
        out->headers_size = out->image_size;
    if (out->image_size < out->headers_size) {
        set_error(err, err_cap, "invalid SizeOfImage");
        return false;
    }
    return true;
}

bool pe_rva_to_offset(const PeImage* pe, u32 rva, u32* out_offset) {
    if (rva < pe->headers_size) {
        if (rva >= pe->raw_size)
            return false;
        *out_offset = rva;
        return true;
    }
    for (u32 i = 0; i < pe->section_count; i++) {
        const SectionHeader* s = &pe->sections[i];
        u32 vsize = s->VirtualSize ? s->VirtualSize : s->SizeOfRawData;
        if (rva >= s->VirtualAddress && (rva - s->VirtualAddress) < vsize) {
            u32 delta = rva - s->VirtualAddress;
            if (delta >= s->SizeOfRawData)
                return false;
            if (s->PointerToRawData > pe->raw_size ||
                delta >= pe->raw_size - s->PointerToRawData)
                return false;
            *out_offset = s->PointerToRawData + delta;
            return true;
        }
    }
    return false;
}

bool pe_rva_to_ptr(const PeImage* pe, u32 rva, const u8** out_ptr, u32* out_avail) {
    u32 off;
    if (!pe_rva_to_offset(pe, rva, &off))
        return false;
    *out_ptr = pe->raw + off;
    *out_avail = (u32)(pe->raw_size - off);
    return true;
}

const char* pe_section_name(const SectionHeader* s, char out[9]) {
    memcpy(out, s->Name, 8);
    out[8] = 0;
    return out;
}

bool pe_apply_relocations(u8* image, const PeImage* pe, u32 base) {
    u32 delta = base - pe->image_base;
    if (pe->opt->NumberOfRvaAndSizes <= kDirReloc)
        return delta == 0;
    const DataDirectory& dd = pe->opt->DataDir[kDirReloc];
    if (!dd.VirtualAddress || !dd.Size)
        return delta == 0;
    if (dd.VirtualAddress >= pe->image_size || dd.Size > pe->image_size - dd.VirtualAddress) {
        LOG_ERROR("loader: relocation directory out of range");
        return false;
    }

    u32 off = 0;
    u32 applied = 0;
    while (off < dd.Size) {
        if (dd.Size - off < 8) {
            LOG_ERROR("loader: truncated relocation block");
            return false;
        }
        u32 page_rva = *(u32*)(image + dd.VirtualAddress + off);
        u32 block_size = *(u32*)(image + dd.VirtualAddress + off + 4);
        if (block_size < 8 || block_size > dd.Size - off || (block_size & 1)) {
            LOG_ERROR("loader: invalid relocation block size %u", block_size);
            return false;
        }
        u32 count = (block_size - 8) / 2;
        u16* entries = (u16*)(image + dd.VirtualAddress + off + 8);
        for (u32 i = 0; i < count; i++) {
            u16 e = entries[i];
            u32 type = e >> 12;
            u64 rva64 = (u64)page_rva + (e & 0xfffu);
            if (type == 0)
                continue;
            if (type != 3) {
                if (delta) {
                    LOG_ERROR("loader: unsupported relocation type %u at rva %08x", type, (u32)rva64);
                    return false;
                }
                continue;
            }
            if (rva64 + 4 > pe->image_size) {
                LOG_ERROR("loader: relocation rva %08x out of range", (u32)rva64);
                return false;
            }
            u32* p = (u32*)(image + (u32)rva64);
            *p += delta;
            applied++;
        }
        off += block_size;
    }
    if (delta)
        LOG_DEBUG("loader: applied %u HIGHLOW relocations (delta %+d)", applied, (i32)delta);
    return true;
}
