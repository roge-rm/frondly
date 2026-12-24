#pragma once

// Drops the arguments a method doesn't have, going by the application's own type information. Arguments are in reverse
// order, and OneNote 2007 doesn't have the last ones of 2010's methods.
template <class TypeInfo>
void dropExtraArguments(TypeInfo& info, DISPID id, VARIANT*& arguments, UINT& count) {
    TYPEATTR* type = nullptr;
    if (FAILED(info.GetTypeAttr(&type))) return;
    const UINT functions = type->cFuncs;
    info.ReleaseTypeAttr(type);
    for (UINT i = 0; i < functions; ++i) {
        FUNCDESC* function = nullptr;
        if (FAILED(info.GetFuncDesc(i, &function))) continue;
        const bool found = function->memid == id;
        const UINT taken = function->cParams;
        info.ReleaseFuncDesc(function);
        if (!found) continue;
        if (count > taken) {
            arguments += count - taken;
            count = taken;
        }
        return;
    }
}
