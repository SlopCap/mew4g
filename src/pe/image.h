#pragma once

#include "core/common.h"

constexpr u16 kDosMagic = 0x5a4d;
constexpr u32 kNtSignature = 0x00004550;
constexpr u16 kPe32Magic = 0x010b;
constexpr u16 kMachineI386 = 0x014c;

constexpr u32 kDirExport = 0;
constexpr u32 kDirImport = 1;
constexpr u32 kDirTls = 9;
constexpr u32 kDirDelayImport = 13;

struct PACKED DosHeader {
    u16 e_magic;
    u16 e_cblp;
    u16 e_cp;
    u16 e_crlc;
    u16 e_cparhdr;
    u16 e_minalloc;
    u16 e_maxalloc;
    u16 e_ss;
    u16 e_sp;
    u16 e_csum;
    u16 e_ip;
    u16 e_cs;
    u16 e_lfarlc;
    u16 e_ovno;
    u16 e_res[4];
    u16 e_oemid;
    u16 e_oeminfo;
    u16 e_res2[10];
    u32 e_lfanew;
};
static_assert(offsetof(DosHeader, e_lfanew) == 0x3c, "DOS header layout");

struct FileHeader {
    u16 Machine;
    u16 NumberOfSections;
    u32 TimeDateStamp;
    u32 PointerToSymbolTable;
    u32 NumberOfSymbols;
    u16 SizeOfOptionalHeader;
    u16 Characteristics;
};

struct DataDirectory {
    u32 VirtualAddress;
    u32 Size;
};

struct OptionalHeader32 {
    u16 Magic;
    u8 MajorLinkerVersion;
    u8 MinorLinkerVersion;
    u32 SizeOfCode;
    u32 SizeOfInitializedData;
    u32 SizeOfUninitializedData;
    u32 AddressOfEntryPoint;
    u32 BaseOfCode;
    u32 BaseOfData;
    u32 ImageBase;
    u32 SectionAlignment;
    u32 FileAlignment;
    u16 MajorOperatingSystemVersion;
    u16 MinorOperatingSystemVersion;
    u16 MajorImageVersion;
    u16 MinorImageVersion;
    u16 MajorSubsystemVersion;
    u16 MinorSubsystemVersion;
    u32 Win32VersionValue;
    u32 SizeOfImage;
    u32 SizeOfHeaders;
    u32 CheckSum;
    u16 Subsystem;
    u16 DllCharacteristics;
    u32 SizeOfStackReserve;
    u32 SizeOfStackCommit;
    u32 SizeOfHeapReserve;
    u32 SizeOfHeapCommit;
    u32 LoaderFlags;
    u32 NumberOfRvaAndSizes;
    DataDirectory DataDir[16];
};
static_assert(offsetof(OptionalHeader32, ImageBase) == 0x1c, "optional header layout");
static_assert(offsetof(OptionalHeader32, AddressOfEntryPoint) == 0x10, "optional header layout");
static_assert(offsetof(OptionalHeader32, SizeOfImage) == 0x38, "optional header layout");
static_assert(offsetof(OptionalHeader32, DataDir) == 0x60, "optional header layout");
static_assert(sizeof(OptionalHeader32) == 0xe0, "optional header size");

struct SectionHeader {
    char Name[8];
    u32 VirtualSize;
    u32 VirtualAddress;
    u32 SizeOfRawData;
    u32 PointerToRawData;
    u32 PointerToRelocations;
    u32 PointerToLinenumbers;
    u16 NumberOfRelocations;
    u16 NumberOfLinenumbers;
    u32 Characteristics;
};

struct ExportDirectory {
    u32 Characteristics;
    u32 TimeDateStamp;
    u16 MajorVersion;
    u16 MinorVersion;
    u32 Name;
    u32 Base;
    u32 NumberOfFunctions;
    u32 NumberOfNames;
    u32 AddressOfFunctions;
    u32 AddressOfNames;
    u32 AddressOfNameOrdinals;
};

struct ImportDescriptor {
    u32 OriginalFirstThunk;
    u32 TimeDateStamp;
    u32 ForwarderChain;
    u32 Name;
    u32 FirstThunk;
};

struct TlsDirectory32 {
    u32 StartAddressOfRawData;
    u32 EndAddressOfRawData;
    u32 AddressOfIndex;
    u32 AddressOfCallBacks;
    u32 SizeOfZeroFill;
    u32 Characteristics;
};

struct PeImage {
    const u8* raw;
    usize raw_size;
    const DosHeader* dos;
    const FileHeader* file;
    const OptionalHeader32* opt;
    const SectionHeader* sections;
    u32 section_count;
    u32 image_size;
    u32 headers_size;
    u32 entry_rva;
    u32 image_base;
    bool is_dll;
};

struct PeSection {
    const SectionHeader* hdr;
    u32 rva;
    u32 virtual_size;
    u32 raw_size;
    u32 raw_offset;
    u32 characteristics;
};

bool pe_parse(const void* data, usize size, PeImage* out, char* err, usize err_cap);
bool pe_apply_relocations(u8* image, const PeImage* pe, u32 base);
bool pe_rva_to_offset(const PeImage* pe, u32 rva, u32* out_offset);
bool pe_rva_to_ptr(const PeImage* pe, u32 rva, const u8** out_ptr, u32* out_avail);
const char* pe_section_name(const SectionHeader* s, char out[9]);
