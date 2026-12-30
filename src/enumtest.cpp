// Lists DirectShow video capture sources the way apps do, binds ours (by their CLSIDs, as users can rename them) and prints
// their formats. Build as x86 or x64 to check that bitness's registration.
#include <dshow.h>
#include <stdio.h>
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

int main() {
    CoInitialize(nullptr);
    ICreateDevEnum *de = nullptr;
    IEnumMoniker *em = nullptr;
    int found = 0;
    CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum, (void **)&de);
    if (de && de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) == S_OK) {
        for (IMoniker *m; em->Next(1, &m, nullptr) == S_OK; m->Release()) {
            IPropertyBag *bag;
            VARIANT name;
            VariantInit(&name);
            if (FAILED(m->BindToStorage(nullptr, nullptr, IID_IPropertyBag, (void **)&bag))) continue;
            bag->Read(L"FriendlyName", &name, nullptr);
            VARIANT id;
            VariantInit(&id);
            const bool ours = SUCCEEDED(bag->Read(L"CLSID", &id, nullptr)) && id.vt == VT_BSTR &&
                              (!_wcsicmp(id.bstrVal, L"{6E2A4C61-7F3B-4E0B-9B52-3D0C2E5A9E01}") || !_wcsicmp(id.bstrVal, L"{6E2A4C65-7F3B-4E0B-9B52-3D0C2E5A9E01}"));
            VariantClear(&id);
            bag->Release();
            printf("%ls\n", name.bstrVal);
            if (ours) {
                IBaseFilter *f;
                IEnumPins *ep;
                IPin *pin;
                IAMStreamConfig *sc;
                if (SUCCEEDED(m->BindToObject(nullptr, nullptr, IID_IBaseFilter, (void **)&f))) {
                    f->EnumPins(&ep);
                    if (ep->Next(1, &pin, nullptr) == S_OK && SUCCEEDED(pin->QueryInterface(IID_IAMStreamConfig, (void **)&sc))) {
                        int n, size;
                        sc->GetNumberOfCapabilities(&n, &size);
                        for (int i = 0; i < n; i++) {
                            AM_MEDIA_TYPE *mt;
                            VIDEO_STREAM_CONFIG_CAPS caps;
                            if (sc->GetStreamCaps(i, &mt, (BYTE *)&caps) != S_OK) continue;
                            auto *v = (VIDEOINFOHEADER *)mt->pbFormat;
                            printf("  %ldx%ld @ %.0f fps\n", v->bmiHeader.biWidth, v->bmiHeader.biHeight, 1e7 / v->AvgTimePerFrame);
                            CoTaskMemFree(mt->pbFormat);
                            CoTaskMemFree(mt);
                        }
                        found += n > 0;
                        sc->Release();
                        pin->Release();
                    }
                    ep->Release();
                    f->Release();
                }
            }
            VariantClear(&name);
        }
        em->Release();
    }
    if (de) de->Release();
    CoUninitialize();
    return found == 2 ? 0 : 1;  // both of our entries
}
