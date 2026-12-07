#include <windows.h>
#include <oleauto.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    BSTR b = SysAllocString(L"hello");
    if (!b || SysStringLen(b) != 5 || SysStringByteLen(b) != 10) {
        out("oleauto alloc failed\n");
        ExitProcess(1);
    }
    VARIANT v;
    VariantInit(&v);
    if (v.vt != VT_EMPTY) { out("oleauto variant init failed\n"); ExitProcess(2); }
    v.vt = VT_BSTR;
    v.bstrVal = b;
    if (FAILED(VariantClear(&v)) || v.vt != VT_EMPTY) {
        out("oleauto variant clear failed\n");
        ExitProcess(3);
    }

    BSTR b2 = SysAllocStringLen(L"world", 5);
    if (!b2 || SysStringLen(b2) != 5) { out("oleauto len failed\n"); ExitProcess(4); }
    if (!SysReAllocString(&b2, L"abcdef") || SysStringLen(b2) != 6) {
        out("oleauto realloc failed\n");
        ExitProcess(5);
    }
    if (!SysReAllocStringLen(&b2, 0, 8) || SysStringLen(b2) != 8 ||
        b2[0] != 'a' || b2[1] != 'b' || b2[2] != 'c' ||
        b2[3] != 'd' || b2[4] != 'e' || b2[5] != 'f') {
        out("oleauto null realloc lost contents\n"); ExitProcess(41);
    }
    SysFreeString(b2);
    {
        SAFEARRAY* empty = 0;
        SAFEARRAY* invalid = (SAFEARRAY*)1;
        if (FAILED(SafeArrayAllocDescriptor(1, &empty)) || !empty ||
            FAILED(SafeArrayDestroy(empty)) ||
            SUCCEEDED(SafeArrayAllocDescriptorEx(VT_NULL, 1, &invalid)) || invalid) {
            out("oleauto descriptor cleanup failed\n"); ExitProcess(42);
        }
    }

    VARIANT src, dst;
    VariantInit(&src);
    VariantInit(&dst);
    src.vt = VT_BSTR;
    src.bstrVal = SysAllocString(L"copy");
    if (FAILED(VariantCopy(&dst, &src)) || dst.vt != VT_BSTR ||
        SysStringLen(dst.bstrVal) != 4) {
        out("oleauto variant copy failed\n");
        ExitProcess(6);
    }
    if (FAILED(VariantCopy(&src, &src)) || src.vt != VT_BSTR ||
        SysStringLen(src.bstrVal) != 4) {
        out("oleauto self copy failed\n"); ExitProcess(8);
    }
    VariantClear(&src);
    VariantClear(&dst);

    {
        SHORT number = 1234;
        VARIANT indirect, nested, copied;
        VariantInit(&indirect); VariantInit(&nested); VariantInit(&copied);
        indirect.vt = VT_BYREF | VT_I2; indirect.piVal = &number;
        nested.vt = VT_BYREF | VT_VARIANT; nested.pvarVal = &indirect;
        if (FAILED(VariantCopyInd(&copied, &nested)) || copied.vt != VT_I2 ||
            copied.iVal != number || FAILED(VariantCopyInd(&indirect, &indirect)) ||
            indirect.vt != VT_I2 || indirect.iVal != number) {
            out("oleauto byref scalar failed\n"); ExitProcess(25);
        }
        VariantClear(&copied); VariantClear(&indirect);
        SAFEARRAYBOUND bound = {2, 0};
        SAFEARRAY* source = SafeArrayCreate(VT_I4, 1, &bound);
        if (!source) { out("oleauto byref array create failed\n"); ExitProcess(26); }
        ((LONG*)source->pvData)[0] = 42;
        VariantInit(&indirect); VariantInit(&copied);
        indirect.vt = VT_BYREF | VT_ARRAY | VT_I4; indirect.pparray = &source;
        if (FAILED(VariantCopyInd(&copied, &indirect)) || copied.parray == source ||
            ((LONG*)copied.parray->pvData)[0] != 42 || FAILED(VariantClear(&copied)) ||
            FAILED(SafeArrayDestroy(source))) {
            out("oleauto byref array ownership failed\n"); ExitProcess(27);
        }
        if (SysAllocStringLen(0, 0x80000000u)) {
            out("oleauto oversized bstr accepted\n"); ExitProcess(28);
        }
    }

    SAFEARRAY* arr = 0;
    LONG lower = -1, upper = -1;
    if (FAILED(SafeArrayAllocDescriptor(1, &arr)) || !arr) {
        out("oleauto descriptor failed\n"); ExitProcess(9);
    }
    arr->rgsabound[0].lLbound = 4;
    arr->rgsabound[0].cElements = 3;
    if (FAILED(SafeArrayGetLBound(arr, 1, &lower)) || lower != 4 ||
        FAILED(SafeArrayGetUBound(arr, 1, &upper)) || upper != 6 ||
        SUCCEEDED(SafeArrayGetLBound(arr, 0, &lower))) {
        out("oleauto bounds failed\n"); ExitProcess(10);
    }

    arr->cbElements = sizeof(BSTR);
    arr->fFeatures = FADF_BSTR;
    if (FAILED(SafeArrayAllocData(arr))) { out("oleauto data failed\n"); ExitProcess(11); }
    ((BSTR*)arr->pvData)[0] = SysAllocString(L"owned");
    VARIANT array_src, array_dst;
    VariantInit(&array_src); VariantInit(&array_dst);
    array_src.vt = VT_ARRAY | VT_BSTR; array_src.parray = arr;
    if (FAILED(VariantCopy(&array_dst, &array_src)) || !array_dst.parray ||
        array_dst.parray == arr || ((BSTR*)array_dst.parray->pvData)[0] == ((BSTR*)arr->pvData)[0] ||
        SysStringLen(((BSTR*)array_dst.parray->pvData)[0]) != 5 ||
        FAILED(VariantClear(&array_src)) || FAILED(VariantClear(&array_dst))) {
        out("oleauto array variant copy failed\n"); ExitProcess(12);
    }

    SAFEARRAYBOUND sab;
    sab.lLbound = 0;
    sab.cElements = 4;
    SAFEARRAY* sa = SafeArrayCreate(VT_I4, 1, &sab);
    LONG* cells = 0;
    VARTYPE vartype = 0;
    if (!sa || sa->cbElements != sizeof(LONG) ||
        FAILED(SafeArrayGetVartype(sa, &vartype)) || vartype != VT_I4 ||
        FAILED(SafeArrayAccessData(sa, (void**)&cells)) || !cells) {
        out("oleauto safearray create failed\n"); ExitProcess(13);
    }
    for (LONG i = 0; i < 4; i++) cells[i] = i + 1;
    if (SafeArrayDestroyDescriptor(sa) != DISP_E_ARRAYISLOCKED || sa->cLocks != 1 ||
        FAILED(SafeArrayUnaccessData(sa)) || sa->cLocks != 0 ||
        SUCCEEDED(SafeArrayUnaccessData(sa))) {
        out("oleauto safearray lock failed\n"); ExitProcess(14);
    }
    if (FAILED(SafeArrayDestroy(sa))) {
        out("oleauto safearray destroy failed\n"); ExitProcess(15);
    }

    {
        SAFEARRAYBOUND one = {2, 0};
        SAFEARRAY* outer = SafeArrayCreate(VT_VARIANT, 1, &one);
        SAFEARRAY* inner = SafeArrayCreate(VT_I4, 1, &one);
        void* locked = 0;
        VARIANT* elements = outer ? (VARIANT*)outer->pvData : 0;
        if (!outer || !inner || FAILED(SafeArrayAccessData(inner, &locked))) {
            out("oleauto nested lock setup failed\n"); ExitProcess(39);
        }
        elements[0].vt = VT_BSTR; elements[0].bstrVal = SysAllocString(L"first");
        elements[1].vt = VT_ARRAY | VT_I4; elements[1].parray = inner;
        if (!elements[0].bstrVal || SafeArrayDestroy(outer) != DISP_E_ARRAYISLOCKED ||
            elements[0].vt != VT_EMPTY || FAILED(SafeArrayUnaccessData(inner)) ||
            FAILED(SafeArrayDestroy(outer))) {
            out("oleauto nested destruction failed\n"); ExitProcess(40);
        }
    }
    {
        SAFEARRAYBOUND dims[2] = {{2, 10}, {3, -2}};
        SAFEARRAY* multi = SafeArrayCreate(VT_R4, 2, dims);
        LONG indices[2] = {11, 0};
        float value = 3.5f;
        void* cell = 0;
        if (!multi || multi->cbElements != 4 ||
            FAILED(SafeArrayGetLBound(multi, 1, &lower)) || lower != 10 ||
            FAILED(SafeArrayGetLBound(multi, 2, &lower)) || lower != -2 ||
            FAILED(SafeArrayPutElement(multi, indices, &value)) ||
            FAILED(SafeArrayPtrOfIndex(multi, indices, &cell)) ||
            cell != (float*)multi->pvData + 5 || *(float*)cell != value ||
            FAILED(SafeArrayDestroy(multi))) {
            out("oleauto multidimensional array failed\n"); ExitProcess(19);
        }
        struct { DWORD hidden; SAFEARRAY descriptor; } external = {0};
        external.hidden = VT_R4;
        external.descriptor.cDims = 1;
        external.descriptor.fFeatures = FADF_HAVEVARTYPE;
        if (FAILED(SafeArrayGetVartype(&external.descriptor, &vartype)) || vartype != VT_R4) {
            out("oleauto external array vartype failed\n"); ExitProcess(24);
        }
        SAFEARRAY* signed_bytes = SafeArrayCreate(VT_I1, 1, &sab);
        if (!signed_bytes || signed_bytes->cbElements != 1 ||
            FAILED(SafeArrayDestroy(signed_bytes)) ||
            SafeArrayCreate(VT_NULL, 1, &sab) || SafeArrayCreate(VT_ARRAY | VT_I4, 1, &sab)) {
            out("oleauto array element types failed\n"); ExitProcess(20);
        }
        SAFEARRAY* strings = SafeArrayCreate(VT_BSTR, 1, &sab);
        LONG index = 0;
        BSTR item = SysAllocString(L"item");
        if (!strings || !item || FAILED(SafeArrayPutElement(strings, &index, item))) {
            out("oleauto array bstr put failed\n"); ExitProcess(21);
        }
        SysFreeString(item);
        if (!((BSTR*)strings->pvData)[0] ||
            SysStringLen(((BSTR*)strings->pvData)[0]) != 4 ||
            FAILED(SafeArrayPutElement(strings, &index, 0)) ||
            ((BSTR*)strings->pvData)[0] || FAILED(SafeArrayDestroy(strings))) {
            out("oleauto array bstr ownership failed\n"); ExitProcess(22);
        }
        if (FAILED(SafeArrayDestroy(0)) || FAILED(SafeArrayCopy(0, &strings)) || strings) {
            out("oleauto null array failed\n"); ExitProcess(23);
        }
    }

    USHORT want_date = (USHORT)(((2020 - 1980) << 9) | (6 << 5) | 15);
    USHORT want_time = (USHORT)((12 << 11) | (34 << 5) | 28);
    USHORT got_date = 0, got_time = 0;
    double vtime = 0;
    if (!DosDateTimeToVariantTime(want_date, want_time, &vtime) ||
        !VariantTimeToDosDateTime(vtime, &got_date, &got_time) ||
        got_date != want_date || got_time != want_time) {
        out("oleauto dos time failed\n"); ExitProcess(16);
    }

    GUID clsid = {0};
    IUnknown* active = (IUnknown*)1;
    if (SUCCEEDED(GetActiveObject(&clsid, 0, &active)) || active) {
        out("oleauto active object failed\n"); ExitProcess(17);
    }

    BSTR b3 = SysAllocStringByteLen("abcd", 4);
    if (!b3 || SysStringByteLen(b3) != 4 || ((unsigned char*)b3)[4] ||
        ((unsigned char*)b3)[5]) { out("oleauto byte len failed\n"); ExitProcess(7); }
    SysFreeString(b3);
    {
        BSTR raw = SysAllocStringByteLen("A\0B", 3), roundtrip = 0;
        SAFEARRAY* bytes = 0;
        VARTYPE type = VT_EMPTY;
        if (!raw || FAILED(VectorFromBstr(raw, &bytes)) || !bytes ||
            FAILED(SafeArrayGetVartype(bytes, &type)) || type != VT_UI1 ||
            bytes->cbElements != 1 || bytes->rgsabound[0].cElements != 3 ||
            FAILED(BstrFromVector(bytes, &roundtrip)) || SysStringByteLen(roundtrip) != 3 ||
            ((char*)roundtrip)[0] != 'A' || ((char*)roundtrip)[1] != 0 ||
            ((char*)roundtrip)[2] != 'B') {
            out("oleauto byte vector failed\n"); ExitProcess(35);
        }
        SysFreeString(raw); SysFreeString(roundtrip); SafeArrayDestroy(bytes);
        bytes = SafeArrayCreateVector(VT_I4, 0, 1);
        if (!bytes || SUCCEEDED(BstrFromVector(bytes, &roundtrip))) {
            out("oleauto invalid vector failed\n"); ExitProcess(36);
        }
        SafeArrayDestroy(bytes);
        VARIANT src, dst;
        VariantInit(&src); VariantInit(&dst);
        src.vt = VT_BSTR; src.bstrVal = SysAllocString(L"not a number");
        if (VariantChangeType(&dst, &src, 0, VT_I4) != DISP_E_TYPEMISMATCH) {
            out("oleauto invalid numeric string failed\n"); ExitProcess(37);
        }
        VariantClear(&src); VariantClear(&dst);
        src.vt = VT_I4; src.lVal = 123;
        if (FAILED(VariantChangeType(&dst, &src, 0, VT_BSTR)) ||
            SysStringLen(dst.bstrVal) != 3 || lstrcmpW(dst.bstrVal, L"123")) {
            out("oleauto numeric string failed\n"); ExitProcess(38);
        }
        VariantClear(&dst);
        BSTR bool_text = 0;
        if (FAILED(VarBstrFromBool(VARIANT_TRUE, 0, 0, &bool_text)) ||
            lstrcmpW(bool_text, L"True")) {
            out("oleauto bool string failed\n"); ExitProcess(44);
        }
        SysFreeString(bool_text); bool_text = 0;
        src.vt = VT_BOOL; src.boolVal = VARIANT_FALSE;
        if (FAILED(VariantChangeType(&dst, &src, 0, VT_BSTR)) ||
            lstrcmpW(dst.bstrVal, L"False")) {
            out("oleauto bool variant string failed\n"); ExitProcess(45);
        }
        VariantClear(&dst);
        src.vt = VT_BSTR; src.bstrVal = SysAllocString(L"true");
        if (FAILED(VariantChangeType(&dst, &src, 0, VT_BOOL)) ||
            dst.vt != VT_BOOL || dst.boolVal != VARIANT_TRUE) {
            out("oleauto string bool failed\n"); ExitProcess(46);
        }
        VariantClear(&src); VariantClear(&dst);
    }
    {
        VARIANT left, right, result;
        VariantInit(&left); VariantInit(&right); VariantInit(&result);
        left.vt = VT_I4; left.lVal = 5;
        right.vt = VT_R8; right.dblVal = 0.25;
        if (VarIdiv(&left, &right, &result) != DISP_E_DIVBYZERO) {
            out("oleauto integer fractional divisor failed\n"); ExitProcess(41);
        }
        left.lVal = (LONG)0x80000000u; right.vt = VT_I4; right.lVal = -1;
        if (VarIdiv(&left, &right, &result) != DISP_E_OVERFLOW) {
            out("oleauto integer division overflow failed\n"); ExitProcess(42);
        }
        left.lVal = 9; right.lVal = 2;
        if (FAILED(VarIdiv(&left, &right, &result)) || result.vt != VT_I4 || result.lVal != 4) {
            out("oleauto integer division failed\n"); ExitProcess(43);
        }
        VariantClear(&result);
    }
    {
        DECIMAL d = {0};
        LONG n = 0;
        d.Lo64 = 125; d.scale = 2;
        double value = 0;
        if (FAILED(VarR8FromDec(&d, &value)) || value != 1.25 ||
            FAILED(VarDecFromR8(1.25, &d)) || d.scale != 2 || d.Lo64 != 125 ||
            VarI4FromR8(1e20, &n) != DISP_E_OVERFLOW) {
            out("oleauto decimal conversion failed\n"); ExitProcess(29);
        }
        VARIANT v, dst;
        VariantInit(&v); VariantInit(&dst);
        v.vt = VT_I4; v.lVal = 42;
        if (FAILED(VariantChangeType(&v, &v, 0, VT_R8)) || v.vt != VT_R8 || v.dblVal != 42) {
            out("oleauto in-place conversion failed\n"); ExitProcess(30);
        }
        LONG number = 123;
        v.vt = VT_BYREF | VT_I4; v.plVal = &number;
        if (FAILED(VariantChangeType(&dst, &v, 0, VT_R8)) || dst.vt != VT_R8 || dst.dblVal != 123) {
            out("oleauto byref conversion failed\n"); ExitProcess(31);
        }
    }
    {
        ICreateErrorInfo* create = 0;
        IErrorInfo* info = 0;
        BSTR description = 0;
        static const GUID iid = {0x1cf2b120, 0x547d, 0x101b, {0x8e,0x65,0x08,0x00,0x2b,0x2b,0xd1,0x19}};
        if (FAILED(CreateErrorInfo(&create)) ||
            FAILED(create->lpVtbl->SetDescription(create, L"error")) ||
            FAILED(create->lpVtbl->QueryInterface(create, &iid, (void**)&info)) ||
            FAILED(info->lpVtbl->GetDescription(info, &description)) ||
            lstrcmpW(description, L"error")) {
            out("oleauto error info failed\n"); ExitProcess(32);
        }
        SysFreeString(description);
        info->lpVtbl->Release(info); create->lpVtbl->Release(create);
    }
    {
        ICreateErrorInfo* create = 0;
        IErrorInfo* info = 0;
        SAFEARRAY* array;
        SAFEARRAYBOUND bound = {1, 0};
        static const GUID iid = {0x1cf2b120, 0x547d, 0x101b, {0x8e,0x65,0x08,0x00,0x2b,0x2b,0xd1,0x19}};
        if (FAILED(CreateErrorInfo(&create)) ||
            FAILED(create->lpVtbl->QueryInterface(create, &iid, (void**)&info)) ||
            !(array = SafeArrayCreate(VT_UNKNOWN, 1, &bound))) {
            out("oleauto destroy data setup failed\n"); ExitProcess(33);
        }
        ((IUnknown**)array->pvData)[0] = (IUnknown*)info;
        info->lpVtbl->AddRef(info);
        if (FAILED(SafeArrayDestroyData(array)) || array->pvData ||
            info->lpVtbl->Release(info) != 1 || create->lpVtbl->Release(create) != 0 ||
            FAILED(SafeArrayDestroyDescriptor(array))) {
            out("oleauto destroy data ownership failed\n"); ExitProcess(34);
        }
    }
    {
        VARIANT nullv, emptyv, left, right;
        static const WCHAR embedded_a[] = {'a', 0, 'b'};
        static const WCHAR embedded_c[] = {'a', 0, 'c'};
        VariantInit(&nullv); VariantInit(&emptyv);
        nullv.vt = VT_NULL;
        if (VarCmp(&nullv, &emptyv, 0, 0) != 3) {
            out("oleauto varcmp null failed\n"); ExitProcess(35);
        }
        VariantInit(&left); VariantInit(&right);
        left.vt = VT_BSTR; left.bstrVal = SysAllocString(L"abc");
        right.vt = VT_BSTR; right.bstrVal = SysAllocString(L"ABC");
        if (VarCmp(&left, &right, 0, 0) != 2 ||
            VarCmp(&left, &right, 0, NORM_IGNORECASE) != 1) {
            out("oleauto varcmp ignorecase failed\n"); ExitProcess(36);
        }
        VariantClear(&left); VariantClear(&right);
        VariantInit(&left); VariantInit(&right);
        left.vt = VT_BSTR; left.bstrVal = SysAllocStringLen(embedded_a, 3);
        right.vt = VT_BSTR; right.bstrVal = SysAllocStringLen(embedded_c, 3);
        if (VarCmp(&left, &right, 0, 0) != 0) {
            out("oleauto varcmp embedded nul failed\n"); ExitProcess(37);
        }
        VariantClear(&left); VariantClear(&right);
    }
    out("oleauto ok\n");
    ExitProcess(0);
}
