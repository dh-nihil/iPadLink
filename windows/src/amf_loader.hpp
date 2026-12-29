#pragma once

#if IPADLINK_HAS_AMF

#include <windows.h>
#include <core/Factory.h>
#include <core/Platform.h>
#include <core/Result.h>

#include <cstdint>

namespace ipadlink::win {

// Dynamic loader for AMD amfrt64.dll (zero compile-time dependency on AMF static libs).
class AmfLoader {
public:
    AmfLoader() = default;
    ~AmfLoader() { unload(); }

    AmfLoader(const AmfLoader&) = delete;
    AmfLoader& operator=(const AmfLoader&) = delete;

    bool load() {
        if (factory_) {
            return true;
        }
        dll_ = LoadLibraryW(L"amfrt64.dll");
        if (!dll_) {
            return false;
        }
        auto queryVersionFn = reinterpret_cast<AMFQueryVersion_Fn>(GetProcAddress(dll_, AMF_QUERY_VERSION_FUNCTION_NAME));
        auto initFn = reinterpret_cast<AMFInit_Fn>(GetProcAddress(dll_, AMF_INIT_FUNCTION_NAME));
        if (!queryVersionFn || !initFn) {
            unload();
            return false;
        }
        if (queryVersionFn(&runtimeVersion_) != AMF_OK) {
            unload();
            return false;
        }
        if (initFn(AMF_FULL_VERSION, &factory_) != AMF_OK || !factory_) {
            unload();
            return false;
        }
        return true;
    }

    void unload() {
        factory_ = nullptr;
        if (dll_) {
            FreeLibrary(dll_);
            dll_ = nullptr;
        }
    }

    [[nodiscard]] amf::AMFFactory* factory() const noexcept { return factory_; }
    [[nodiscard]] amf_uint64 version() const noexcept { return runtimeVersion_; }

private:
    HMODULE dll_ = nullptr;
    amf::AMFFactory* factory_ = nullptr;
    amf_uint64 runtimeVersion_ = 0;
};

}  // namespace ipadlink::win

#endif  // IPADLINK_HAS_AMF
