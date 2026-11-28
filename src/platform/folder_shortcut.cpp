#include "platform/folder_shortcut.h"

#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <ObjIdl.h>
#include <ShObjIdl.h>
#include <wrl/client.h>

namespace lss::platform::folder_shortcut {

std::int32_t Make(const std::filesystem::path& link, const std::filesystem::path& target, std::wstring_view description) noexcept
{
    // A thread already in the multithreaded apartment keeps it (RPC_E_CHANGED_MODE); the link object works in either.
    const HRESULT entered = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    HRESULT       result  = S_OK;
    {
        Microsoft::WRL::ComPtr<IShellLinkW>  shellLink;
        Microsoft::WRL::ComPtr<IPersistFile> file;
        try
        {
            const std::wstring tooltip(description);
            result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shellLink));
            if (SUCCEEDED(result))
            {
                result = shellLink->SetPath(target.c_str());
            }
            if (SUCCEEDED(result))
            {
                result = shellLink->SetDescription(tooltip.c_str());
            }
            if (SUCCEEDED(result))
            {
                result = shellLink.As(&file);
            }
            if (SUCCEEDED(result))
            {
                result = file->Save(link.c_str(), TRUE);
            }
        }
        catch (...)
        {
            result = E_OUTOFMEMORY;  // the tooltip's copy
        }
    }  // the interfaces released before the apartment is left
    if (SUCCEEDED(entered))
    {
        CoUninitialize();
    }
    return SUCCEEDED(result) ? 0 : static_cast<std::int32_t>(result);
}

}  // namespace lss::platform::folder_shortcut
