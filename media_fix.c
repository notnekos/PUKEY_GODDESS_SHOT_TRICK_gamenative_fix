#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mftransform.h>
#include <stddef.h>

#pragma comment(linker, "/export:GetFileVersionInfoW=KERNELBASE.GetFileVersionInfoW")
#pragma comment(linker, "/export:GetFileVersionInfoSizeW=KERNELBASE.GetFileVersionInfoSizeW")
#pragma comment(linker, "/export:VerQueryValueW=KERNELBASE.VerQueryValueW")

typedef HRESULT (WINAPI *EnumDecoders)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO *,
                                      const MFT_REGISTER_TYPE_INFO *, IMFActivate ***, UINT32 *);
typedef HRESULT (STDMETHODCALLTYPE *ActivateDecoder)(IMFActivate *, REFIID, void **);
typedef HRESULT (STDMETHODCALLTYPE *TransformMessage)(IMFTransform *, MFT_MESSAGE_TYPE, ULONG_PTR);
typedef FARPROC (WINAPI *LookupProcedure)(HMODULE, LPCSTR);

static const GUID decoder_marker = {0x06433768, 0x4915, 0x4ab7,
                                    {0xab, 0x33, 0x45, 0x90, 0xe9, 0x41, 0xaa, 0xb9}};
static SRWLOCK hooks_lock = SRWLOCK_INIT;
static LookupProcedure original_get_proc_address;
static WCHAR log_path[MAX_PATH];

struct method_hook {
    PVOID *slot;
    PVOID original;
};

static struct method_hook activators[8], transforms[8];

static void log_message(const char *message)
{
    DWORD written;
    HANDLE log;

    if (!log_path[0]) return;
    log = CreateFileW(log_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (log == INVALID_HANDLE_VALUE) return;
    WriteFile(log, message, (DWORD)lstrlenA(message), &written, NULL);
    CloseHandle(log);
}

static BOOL replace_pointer(PVOID *slot, PVOID replacement)
{
    DWORD protection, ignored;

    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &protection)) return FALSE;
    InterlockedExchangePointer(slot, replacement);
    VirtualProtect(slot, sizeof(*slot), protection, &ignored);
    return TRUE;
}

static BOOL hook_method(struct method_hook *hooks, PVOID *slot, PVOID replacement)
{
    BOOL installed = FALSE;

    AcquireSRWLockExclusive(&hooks_lock);
    for (size_t index = 0; index < ARRAYSIZE(activators); ++index) {
        struct method_hook *hook = &hooks[index];
        if (hook->slot == slot) {
            installed = TRUE;
            break;
        }
        if (!hook->slot) {
            hook->original = *slot;
            installed = replace_pointer(slot, replacement);
            if (installed) hook->slot = slot;
            break;
        }
    }
    ReleaseSRWLockExclusive(&hooks_lock);
    return installed;
}

static PVOID original_method(const struct method_hook *hooks, PVOID *slot)
{
    PVOID original = NULL;

    AcquireSRWLockShared(&hooks_lock);
    for (size_t index = 0; index < ARRAYSIZE(activators) && hooks[index].slot; ++index) {
        if (hooks[index].slot == slot) {
            original = hooks[index].original;
            break;
        }
    }
    ReleaseSRWLockShared(&hooks_lock);
    return original;
}

static HRESULT STDMETHODCALLTYPE process_message(IMFTransform *transform, MFT_MESSAGE_TYPE message,
                                                 ULONG_PTR parameter)
{
    PVOID *slot = (PVOID *)&transform->lpVtbl->ProcessMessage;
    TransformMessage forward = (TransformMessage)original_method(transforms, slot);

    /* Vtables can be shared by other Media Foundation clients in this process. */
    if (message == MFT_MESSAGE_SET_D3D_MANAGER && parameter) {
        IMFAttributes *attributes;
        UINT32 marked = 0;
        if (SUCCEEDED(IMFTransform_GetAttributes(transform, &attributes))) {
            IMFAttributes_GetUINT32(attributes, &decoder_marker, &marked);
            IMFAttributes_Release(attributes);
        }
        if (marked) return S_OK;
    }
    return forward(transform, message, parameter);
}

static HRESULT STDMETHODCALLTYPE activate_decoder(IMFActivate *activation, REFIID iid, void **out)
{
    PVOID *slot = (PVOID *)&activation->lpVtbl->ActivateObject;
    ActivateDecoder forward = (ActivateDecoder)original_method(activators, slot);
    HRESULT hr = forward(activation, iid, out);
    UINT32 marked = 0;

    if (SUCCEEDED(hr) && out && *out && IsEqualGUID(iid, &IID_IMFTransform) &&
        SUCCEEDED(IMFActivate_GetUINT32(activation, &decoder_marker, &marked)) && marked) {
        IMFTransform *transform = *out;
        IMFAttributes *attributes;
        if (SUCCEEDED(IMFTransform_GetAttributes(transform, &attributes))) {
            HRESULT d3d9 = IMFAttributes_SetUINT32(attributes, &MF_SA_D3D_AWARE, FALSE);
            HRESULT d3d11 = IMFAttributes_SetUINT32(attributes, &MF_SA_D3D11_AWARE, FALSE);
            if (SUCCEEDED(d3d9) && SUCCEEDED(d3d11)) {
                static LONG logged;
                if (SUCCEEDED(IMFAttributes_SetUINT32(attributes, &decoder_marker, TRUE))) {
                    hook_method(transforms, (PVOID *)&transform->lpVtbl->ProcessMessage,
                                (PVOID)process_message);
                }
                if (!InterlockedExchange(&logged, 1))
                    log_message("Electra video decoder switched to system-memory output.\r\n");
            }
            IMFAttributes_Release(attributes);
        }
    }
    return hr;
}

static HRESULT WINAPI enum_decoders(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *in,
                                    const MFT_REGISTER_TYPE_INFO *out, IMFActivate ***results, UINT32 *count)
{
    HMODULE mfplat = GetModuleHandleW(L"mfplat.dll");
    EnumDecoders forward = mfplat ? (EnumDecoders)original_get_proc_address(mfplat, "MFTEnumEx") : NULL;
    if (!forward) return E_NOTIMPL;

    HRESULT hr = forward(category, flags, in, out, results, count);
    if (!in || !IsEqualGUID(&category, &MFT_CATEGORY_VIDEO_DECODER) ||
        (!IsEqualGUID(&in->guidSubtype, &MFVideoFormat_H264) &&
         !IsEqualGUID(&in->guidSubtype, &MFVideoFormat_HEVC)))
        return hr;

    if (FAILED(hr) || !results || !*results || !count || !*count) {
        static LONG logged;
        if (!InterlockedExchange(&logged, 1))
            log_message("Media Foundation returned no matching video decoder.\r\n");
        return hr;
    }
    for (UINT32 index = 0; index < *count; ++index) {
        IMFActivate *activation = (*results)[index];
        if (activation && hook_method(activators, (PVOID *)&activation->lpVtbl->ActivateObject,
                                      (PVOID)activate_decoder))
            IMFActivate_SetUINT32(activation, &decoder_marker, TRUE);
    }
    return hr;
}

static FARPROC WINAPI get_proc_address(HMODULE module, LPCSTR name)
{
    FARPROC address = original_get_proc_address(module, name);
    if (address && !IS_INTRESOURCE(name) && lstrcmpA(name, "MFTEnumEx") == 0 &&
        module == GetModuleHandleW(L"mfplat.dll"))
        return (FARPROC)enum_decoders;
    return address;
}

static BOOL install_hook(BYTE *image)
{
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)image;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(image + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return FALSE;
    DWORD imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!imports) return FALSE;

    const IMAGE_IMPORT_DESCRIPTOR *entry = (const IMAGE_IMPORT_DESCRIPTOR *)(image + imports);
    for (; entry->Name; ++entry) {
        if (!entry->OriginalFirstThunk || lstrcmpiA((const char *)(image + entry->Name), "kernel32.dll"))
            continue;

        const IMAGE_THUNK_DATA64 *names = (const IMAGE_THUNK_DATA64 *)(image + entry->OriginalFirstThunk);
        IMAGE_THUNK_DATA64 *addresses = (IMAGE_THUNK_DATA64 *)(image + entry->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++addresses) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            const IMAGE_IMPORT_BY_NAME *import = (const IMAGE_IMPORT_BY_NAME *)(image + names->u1.AddressOfData);
            if (lstrcmpA((const char *)import->Name, "GetProcAddress") == 0) {
                original_get_proc_address = (LookupProcedure)(PVOID)addresses->u1.Function;
                return replace_pointer((PVOID *)&addresses->u1.Function, (PVOID)get_proc_address);
            }
        }
    }
    return FALSE;
}

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID reserved)
{
    static const WCHAR game_name[] = L"PUKEY_GODDESS_SHOT_TRICK-Win64-Shipping.exe";
    static const WCHAR log_name[] = L"GameNative-Electra-fix.log";
    WCHAR image_path[MAX_PATH];
    DWORD length;
    WCHAR *name;
    (void)dll;
    (void)reserved;

    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    length = GetModuleFileNameW(NULL, image_path, ARRAYSIZE(image_path));
    if (!length || length >= ARRAYSIZE(image_path)) return TRUE;
    name = image_path + length;
    while (name > image_path && name[-1] != L'\\') --name;
    if (lstrcmpiW(name, game_name) != 0) return TRUE;
    if (name - image_path + ARRAYSIZE(log_name) <= ARRAYSIZE(log_path)) {
        CopyMemory(log_path, image_path, (name - image_path) * sizeof(WCHAR));
        CopyMemory(log_path + (name - image_path), log_name, sizeof(log_name));
    }
    log_message(install_hook((BYTE *)GetModuleHandleW(NULL))
                ? "GameNative Electra fix loaded.\r\n" : "GameNative Electra fix could not attach.\r\n");
    return TRUE;
}
