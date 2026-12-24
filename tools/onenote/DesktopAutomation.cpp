#include <windows.h>
#include <oleauto.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "Arguments.h"

namespace {
struct Text {
    BSTR value = nullptr;
    Text() = default;
    explicit Text(const std::wstring& text) : value(SysAllocStringLen(text.data(), text.size())) {}
    ~Text() { SysFreeString(value); }
};

VARIANT value(VARTYPE type, long number) {
    VARIANT arg{};
    arg.vt = type;
    if (type == VT_BOOL) arg.boolVal = static_cast<VARIANT_BOOL>(number);
    else arg.lVal = number;
    return arg;
}

VARIANT input(BSTR text) {
    VARIANT arg{};
    arg.vt = VT_BSTR;
    arg.bstrVal = text;
    return arg;
}

VARIANT output(BSTR& text) {
    VARIANT arg{};
    arg.vt = VT_BSTR | VT_BYREF;
    arg.pbstrVal = &text;
    return arg;
}

HRESULT invoke(IDispatch& app, const wchar_t* name, VARIANT* arguments, UINT count) {
    LPOLESTR names[] = {const_cast<LPOLESTR>(name)};
    DISPID id;
    HRESULT result = app.GetIDsOfNames(IID_NULL, names, 1, LOCALE_USER_DEFAULT, &id);
    if (FAILED(result)) return result;
    ITypeInfo* info = nullptr;
    if (SUCCEEDED(app.GetTypeInfo(0, LOCALE_USER_DEFAULT, &info)) && info) {
        dropExtraArguments(*info, id, arguments, count);
        info->Release();
    }
    DISPPARAMS params{arguments, nullptr, count, 0};
    EXCEPINFO error{};
    result = app.Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &params,
                        nullptr, &error, nullptr);
    if (result == DISP_E_EXCEPTION && FAILED(error.scode)) result = error.scode;
    SysFreeString(error.bstrSource);
    SysFreeString(error.bstrDescription);
    SysFreeString(error.bstrHelpFile);
    return result;
}

int digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool decode(const std::string& hex, std::wstring& text) {
    if (hex.size() % 2) return false;
    std::string bytes;
    bytes.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int high = digit(hex[i]), low = digit(hex[i + 1]);
        if (high < 0 || low < 0) return false;
        bytes += static_cast<char>((high << 4) + low);
    }
    if (bytes.empty()) return true;
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                         bytes.data(), bytes.size(), nullptr, 0);
    if (!size) return false;
    text.resize(size);
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                               bytes.data(), bytes.size(), text.data(), size) == size;
}

std::string encode(BSTR text) {
    if (!text) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, SysStringLen(text), nullptr, 0, nullptr, nullptr);
    std::string bytes(size, '\0');
    if (size) WideCharToMultiByte(CP_UTF8, 0, text, SysStringLen(text), bytes.data(), size, nullptr, nullptr);
    const char digits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(bytes.size() * 2);
    for (unsigned char c : bytes) {
        hex += digits[c >> 4];
        hex += digits[c & 15];
    }
    return hex;
}

HRESULT run(IDispatch& app, const std::vector<std::string>& fields, Text& reply) {
    const auto& op = fields.front();
    if (op == "hierarchy" && fields.size() == 1) {
        Text root(L"");
        VARIANT args[] = {value(VT_I4, 1), output(reply.value), value(VT_I4, 3), input(root.value)};
        return invoke(app, L"GetHierarchy", args, 4);
    }
    std::wstring text;
    if (fields.size() < 2 || !decode(fields[1], text) || text.empty()) return E_INVALIDARG;
    Text data(text);
    if (op == "pages" && fields.size() == 2) {
        VARIANT args[] = {value(VT_I4, 1), output(reply.value), value(VT_I4, 4), input(data.value)};
        return invoke(app, L"GetHierarchy", args, 4);
    }
    if (op == "read" && fields.size() == 2) {
        VARIANT args[] = {value(VT_I4, 1), value(VT_I4, 0), output(reply.value), input(data.value)};
        return invoke(app, L"GetPageContent", args, 4);
    }
    if (op == "create" && fields.size() == 3) {
        std::wstring changes;
        const std::wstring slot = L"{page}";
        if (!decode(fields[2], changes)) return E_INVALIDARG;
        const auto position = changes.find(slot);
        if (position == std::wstring::npos) return E_INVALIDARG;
        VARIANT args[] = {value(VT_I4, 0), output(reply.value), input(data.value)};
        const HRESULT created = invoke(app, L"CreateNewPage", args, 3);
        if (FAILED(created) || !reply.value) return created;
        changes.replace(position, slot.size(), std::wstring(reply.value, SysStringLen(reply.value)));
        Text page(changes);
        VARIANT timestamp{};
        timestamp.vt = VT_DATE;
        VARIANT updateArgs[] = {value(VT_BOOL, VARIANT_FALSE), value(VT_I4, 1), timestamp, input(page.value)};
        // The page exists even if this fails, so its ID is still returned.
        invoke(app, L"UpdatePageContent", updateArgs, 4);
        return S_OK;
    }
    if (op == "write" && fields.size() == 5) {
        char* end = nullptr;
        errno = 0;
        const double date = std::strtod(fields[2].c_str(), &end);
        if (errno || *end || !std::isfinite(date) || date < 0) return E_INVALIDARG;
        std::wstring id, expected;
        if (!decode(fields[3], id) || id.empty() || !decode(fields[4], expected)) return E_INVALIDARG;
        Text page(id), current;
        VARIANT readArgs[] = {value(VT_I4, 1), value(VT_I4, 0),
            output(current.value), input(page.value)};
        const HRESULT read = invoke(app, L"GetPageContent", readArgs, 4);
        if (FAILED(read)) return read;
        if (!current.value || std::wstring(current.value, SysStringLen(current.value)) != expected)
            return HRESULT_FROM_WIN32(ERROR_RETRY);
        VARIANT timestamp{};
        timestamp.vt = VT_DATE;
        timestamp.date = date;
        VARIANT args[] = {value(VT_BOOL, VARIANT_FALSE), value(VT_I4, 1), timestamp, input(data.value)};
        return invoke(app, L"UpdatePageContent", args, 4);
    }
    return E_INVALIDARG;
}

void error(HRESULT result) {
    std::printf("frondly error %08lx\n", static_cast<unsigned long>(result));
    std::fflush(stdout);
}
}

int main() {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(result)) { error(result); return 1; }
    CLSID clsid{};
    IDispatch* app = nullptr;
    result = CLSIDFromProgID(L"OneNote.Application", &clsid);
    if (SUCCEEDED(result)) result = CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER,
        IID_IDispatch, reinterpret_cast<void**>(&app));
    if (FAILED(result)) {
        error(result);
    } else {
        std::puts("frondly ready");
        std::fflush(stdout);
        std::string line;
        while (std::getline(std::cin, line) && line.size() <= 1024 * 1024) {
            std::vector<std::string> fields;
            for (std::size_t begin = 0, end; ; begin = end + 1) {
                end = line.find(' ', begin);
                fields.push_back(line.substr(begin, end == std::string::npos ? end : end - begin));
                if (end == std::string::npos) break;
            }
            Text reply;
            result = run(*app, fields, reply);
            if (FAILED(result)) error(result);
            else {
                std::printf("frondly ok %s\n", encode(reply.value).c_str());
                std::fflush(stdout);
            }
        }
        app->Release();
    }
    CoUninitialize();
    return 0;
}
