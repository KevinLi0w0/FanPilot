#include "gmwmi.h"

#include <windows.h>
#include <wbemidl.h>
#include <comdef.h>

#include <cstdio>
#include <cstring>

#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

namespace fanpilot {

// WMI 实例名。注意 C++ 字面量里反斜杠要写两次，而 WQL 字符串里
// 反斜杠本身还要再转义一次，所以最终是四个反斜杠。
static const wchar_t* kInstanceName = L"ACPI\\PNP0C14\\0x1_0";
static const wchar_t* kWqlFilter =
    L"SELECT * FROM RW_GMWMI WHERE InstanceName='ACPI\\\\PNP0C14\\\\0x1_0'";

// ------------------------------------------------------------------ 小工具
static std::string HrToStr(HRESULT hr) {
    char b[64];
    snprintf(b, sizeof(b), "0x%08X", (unsigned)hr);
    return b;
}

// 读 VARIANT 里的字节数组。WMI 的 uint8[] 通常以 VT_ARRAY|VT_UI1 返回。
static bool VariantToBytes(VARIANT* v, std::vector<uint8_t>& out) {
    out.clear();
    if (!v) return false;

    if ((v->vt & VT_ARRAY) && (v->vt & VT_UI1)) {
        SAFEARRAY* sa = v->parray;
        if (!sa) return false;
        LONG lo = 0, hi = -1;
        if (FAILED(::SafeArrayGetLBound(sa, 1, &lo))) return false;
        if (FAILED(::SafeArrayGetUBound(sa, 1, &hi))) return false;
        const LONG n = hi - lo + 1;
        if (n <= 0) return false;
        out.resize((size_t)n);
        void* p = nullptr;
        if (FAILED(::SafeArrayAccessData(sa, &p))) return false;
        ::memcpy(out.data(), p, (size_t)n);
        ::SafeArrayUnaccessData(sa);
        return true;
    }
    return false;
}

// 把 32 字节写进 VARIANT（VT_ARRAY|VT_UI1）
static bool BytesToVariant(const uint8_t* data, size_t n, VARIANT& v) {
    ::VariantInit(&v);
    SAFEARRAYBOUND bound;
    bound.lLbound = 0;
    bound.cElements = (ULONG)n;
    SAFEARRAY* sa = ::SafeArrayCreate(VT_UI1, 1, &bound);
    if (!sa) return false;
    void* p = nullptr;
    if (FAILED(::SafeArrayAccessData(sa, &p))) { ::SafeArrayDestroy(sa); return false; }
    ::memcpy(p, data, n);
    ::SafeArrayUnaccessData(sa);
    v.vt = VT_ARRAY | VT_UI1;
    v.parray = sa;
    return true;
}

// ------------------------------------------------------------------ 打开/关闭
bool GmWmi::open(std::string& err) {
    if (ok_) return true;

    HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        comInited_ = true;
    } else if (hr == RPC_E_CHANGED_MODE) {
        // 已经被别的线程以 STA 初始化，继续用即可
    } else {
        err = "CoInitializeEx 失败 " + HrToStr(hr);
        return false;
    }

    // 先确认实例存在，避免后续每次 transact 都失败
    IWbemLocator* loc = nullptr;
    hr = ::CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                            IID_IWbemLocator, (void**)&loc);
    if (FAILED(hr)) {
        err = "CoCreateInstance(WbemLocator) 失败 " + HrToStr(hr);
        return false;
    }

    IWbemServices* svc = nullptr;
    BSTR ns = ::SysAllocString(L"ROOT\\WMI");
    hr = loc->ConnectServer(ns, nullptr, nullptr, nullptr,
                            WBEM_FLAG_CONNECT_USE_MAX_WAIT,
                            nullptr, nullptr, &svc);
    ::SysFreeString(ns);
    loc->Release();

    if (FAILED(hr) || !svc) {
        err = "连接 ROOT\\WMI 失败 " + HrToStr(hr);
        return false;
    }

    hr = ::CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                             RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE,
                             nullptr, EOAC_NONE);
    if (FAILED(hr)) {
        svc->Release();
        err = "CoSetProxyBlanket 失败 " + HrToStr(hr);
        return false;
    }

    // 查询一次实例，确认可达
    IEnumWbemClassObject* en = nullptr;
    BSTR lang = ::SysAllocString(L"WQL");
    BSTR q = ::SysAllocString(kWqlFilter);
    hr = svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                        nullptr, &en);
    ::SysFreeString(lang);
    ::SysFreeString(q);
    svc->Release();

    if (FAILED(hr) || !en) {
        err = "查询 RW_GMWMI 失败 " + HrToStr(hr);
        return false;
    }

    IWbemClassObject* obj = nullptr;
    ULONG got = 0;
    hr = en->Next(2000, 1, &obj, &got);
    en->Release();

    if (FAILED(hr) || got == 0 || !obj) {
        err = "找不到实例 " + std::string("ACPI\\PNP0C14\\0x1_0");
        if (obj) obj->Release();
        return false;
    }
    obj->Release();

    ok_ = true;
    return true;
}

void GmWmi::close() {
    ok_ = false;
    // COM 由进程级管理，这里不 CoUninitialize（服务长期运行，反复初始化代价高）
}

// ------------------------------------------------------------------ 单次事务
bool GmWmi::transact(uint16_t code,
                     uint32_t a2, uint32_t a3, uint32_t a4,
                     uint32_t a5, uint32_t a6,
                     bool write,
                     std::vector<uint8_t>* out) {
    if (!ok_) { fails_++; return false; }

    HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) { fails_++; return false; }

    IWbemLocator* loc = nullptr;
    hr = ::CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                            IID_IWbemLocator, (void**)&loc);
    if (FAILED(hr)) { fails_++; return false; }

    IWbemServices* svc = nullptr;
    BSTR ns = ::SysAllocString(L"ROOT\\WMI");
    hr = loc->ConnectServer(ns, nullptr, nullptr, nullptr,
                            WBEM_FLAG_CONNECT_USE_MAX_WAIT, nullptr, nullptr, &svc);
    ::SysFreeString(ns);
    loc->Release();
    if (FAILED(hr) || !svc) { fails_++; return false; }

    ::CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                        RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE,
                        nullptr, EOAC_NONE);

    bool done = false;
    IEnumWbemClassObject* en = nullptr;
    BSTR lang = ::SysAllocString(L"WQL");
    BSTR q = ::SysAllocString(kWqlFilter);
    hr = svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                        nullptr, &en);
    ::SysFreeString(lang);
    ::SysFreeString(q);

    if (SUCCEEDED(hr) && en) {
        IWbemClassObject* obj = nullptr;
        ULONG got = 0;
        hr = en->Next(2000, 1, &obj, &got);
        if (SUCCEEDED(hr) && got > 0 && obj) {
            // ---- 组包 ----
            uint8_t buf[32] = {0};
            const uint16_t setGet = write ? 64256 : 64000;
            ::memcpy(buf + 0, &setGet, 2);
            ::memcpy(buf + 2, &code,   2);
            ::memcpy(buf + 4,  &a2, 4);
            ::memcpy(buf + 8,  &a3, 4);
            ::memcpy(buf + 12, &a4, 4);
            ::memcpy(buf + 16, &a5, 4);
            ::memcpy(buf + 20, &a6, 4);

            VARIANT v;
            if (BytesToVariant(buf, sizeof(buf), v)) {
                BSTR prop = ::SysAllocString(L"BufferBytes");
                hr = obj->Put(prop, 0, &v, 0);
                ::SysFreeString(prop);
                ::VariantClear(&v);

                if (SUCCEEDED(hr)) {
                    // ---- 回读 ----
                    en->Reset();
                    IWbemClassObject* obj2 = nullptr;
                    ULONG got2 = 0;
                    BSTR lang2 = ::SysAllocString(L"WQL");
                    BSTR q2 = ::SysAllocString(kWqlFilter);
                    IEnumWbemClassObject* en2 = nullptr;
                    if (SUCCEEDED(svc->ExecQuery(lang2, q2,
                            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                            nullptr, &en2)) && en2) {
                        if (SUCCEEDED(en2->Next(2000, 1, &obj2, &got2)) && got2 > 0 && obj2) {
                            VARIANT rv;
                            ::VariantInit(&rv);
                            BSTR rb = ::SysAllocString(L"BufferBytes");
                            if (SUCCEEDED(obj2->Get(rb, 0, &rv, nullptr, nullptr))) {
                                std::vector<uint8_t> data;
                                if (VariantToBytes(&rv, data)) {
                                    if (out) *out = data;
                                    done = true;
                                }
                                ::VariantClear(&rv);
                            }
                            ::SysFreeString(rb);
                            obj2->Release();
                        }
                        en2->Release();
                    }
                    ::SysFreeString(lang2);
                    ::SysFreeString(q2);
                }
            }
            obj->Release();
        }
        en->Release();
    }
    svc->Release();

    if (done) { oks_++; return true; }
    fails_++;
    return false;
}

// ------------------------------------------------------------------ 高层接口
bool GmWmi::readHwInfo(HwInfo& out) {
    std::vector<uint8_t> r;
    if (!transact(512, 0, 0, 0, 0, 0, false, &r) || r.size() < 32) return false;

    auto u32 = [&](size_t off) -> uint32_t {
        uint32_t v = 0;
        ::memcpy(&v, r.data() + off, 4);
        return v;
    };

    out.cpuTemp = (int)u32(4);
    out.gpuTemp = (int)u32(8);
    out.fan1Rpm = (int)u32(12);
    out.fan2Rpm = (int)u32(16);

    // 顺手拿 SKU / 协议版本（失败不影响主流程）
    std::vector<uint8_t> s;
    if (transact(513, 0, 0, 0, 0, 0, false, &s) && s.size() >= 32) {
        uint16_t a0 = 0;
        ::memcpy(&a0, s.data(), 2);
        out.protocol = (int)a0;
        out.sku = (int)u32(4);
    }
    return true;
}

int GmWmi::readPowerMode() {
    std::vector<uint8_t> r;
    if (!transact(768, 0, 0, 0, 0, 0, false, &r) || r.size() < 8) return -1;
    uint32_t v = 0;
    ::memcpy(&v, r.data() + 4, 4);
    return (int)v;
}

} // namespace fanpilot
