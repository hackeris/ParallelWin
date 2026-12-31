/* Use DXC's assembler since optimizing HLSL removes unreachable predecessors. */
#include <dxc/dxcapi.h>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#define CHECK(call)                                                                                            \
    do {                                                                                                       \
        HRESULT hr = (call);                                                                                   \
        if (FAILED(hr)) {                                                                                      \
            std::fprintf(stderr, "%s failed (%08x)\n", #call, static_cast<unsigned>(hr));                       \
            return 1;                                                                                          \
        }                                                                                                      \
    } while (0)

int main(int argc, char **argv) {
    if (argc != 3)
        return 1;
    std::ifstream file(argv[1]);
    std::string text(std::istreambuf_iterator<char>(file), {});
    if (text.empty() || text.size() > UINT32_MAX)
        return 1;
    CComPtr<IDxcUtils> utils;
    CComPtr<IDxcAssembler> assembler;
    CComPtr<IDxcBlobEncoding> source;
    CComPtr<IDxcOperationResult> result;
    CComPtr<IDxcBlob> shader;
    CHECK(DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&utils)));
    CHECK(DxcCreateInstance(CLSID_DxcAssembler, IID_PPV_ARGS(&assembler)));
    CHECK(utils->CreateBlobFromPinned(text.data(), static_cast<UINT32>(text.size()), DXC_CP_UTF8, &source));
    CHECK(assembler->AssembleToContainer(source, &result));
    HRESULT status;
    CHECK(result->GetStatus(&status));
    if (FAILED(status)) {
        CComPtr<IDxcBlobEncoding> errors;
        if (SUCCEEDED(result->GetErrorBuffer(&errors)) && errors)
            std::fwrite(errors->GetBufferPointer(), 1, errors->GetBufferSize(), stderr);
        return 1;
    }
    CHECK(result->GetResult(&shader));
    std::ofstream out(argv[2], std::ios::binary);
    out.write(static_cast<const char *>(shader->GetBufferPointer()), shader->GetBufferSize());
    out.close();
    return out ? 0 : 1;
}
