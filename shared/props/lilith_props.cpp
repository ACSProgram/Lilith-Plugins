#include "lilith_props.h"

#include "lilith_io.h"

namespace lilith {

bool LiveEditAllowed(const PanelState& s) {
    if (!s.hasLiveParams) return false;
    if (s.activeProcessState == kTriglavPlugInFilterRunProcessStateStart) return false;
    return true;
}

bool RequestModify(PanelState& s, TriglavPlugInInt* result) {
    if (s.inRun && s.modifyIssuedThisPass) return false;
    if (result) *result = kTriglavPlugInPropertyCallBackResultModify;
    if (s.inRun) s.modifyIssuedThisPass = true;
    return true;
}

void ForceModify(PanelState& s, TriglavPlugInInt* result) {
    if (result) *result = kTriglavPlugInPropertyCallBackResultModify;
    if (s.inRun) s.modifyIssuedThisPass = true;
}

double ReadDecimal(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyObject prop,
                   int key, double def) {
    if (!ps || !prop || !ps->getDecimalValueProc) return def;
    TriglavPlugInDouble v = def;
    if (ps->getDecimalValueProc(&v, prop, key) != kTriglavPlugInAPIResultSuccess) return def;
    return (double)v;
}

namespace {

bool AddDecimalItem(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyObject prop,
                    TriglavPlugInStringService* ss, TriglavPlugInHostObject host,
                    const PropItem& item) {
    TriglavPlugInStringObject cap = nullptr;
    ss->createWithStringIDProc(&cap, item.stringId, host);
    if (!cap) return false;

    const TriglavPlugInInt inputKind = item.kind == PropKind::Button
        ? kTriglavPlugInPropertyInputKindPushButton
        : kTriglavPlugInPropertyInputKindDefault;

    const TriglavPlugInInt r =
        ps->addItemProc(prop, item.key, kTriglavPlugInPropertyValueTypeDecimal,
                        kTriglavPlugInPropertyValueKindDefault, inputKind, cap, item.accessKey);
    ss->releaseProc(cap);
    if (r != kTriglavPlugInAPIResultSuccess) return false;

    // 按钮是 Decimal + PushButton，取值范围必须给全，否则宿主可能不给它画出来。
    const double minV = item.kind == PropKind::Button ? 0.0 : item.minV;
    const double maxV = item.kind == PropKind::Button ? 1.0 : item.maxV;
    const double def = item.kind == PropKind::Button ? 0.0 : item.def;

    if (ps->setDecimalMinValueProc) ps->setDecimalMinValueProc(prop, item.key, minV);
    if (ps->setDecimalMaxValueProc) ps->setDecimalMaxValueProc(prop, item.key, maxV);
    if (ps->setDecimalDefaultValueProc) ps->setDecimalDefaultValueProc(prop, item.key, def);
    if (ps->setDecimalValueProc) ps->setDecimalValueProc(prop, item.key, def);
    return true;
}

bool AddEnumerationItem(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyService2* ps2,
                        TriglavPlugInPropertyObject prop, TriglavPlugInStringService* ss,
                        TriglavPlugInHostObject host, const PropItem& item) {
    if (!ps2 || !ps2->addEnumerationItemProc || !ps2->setEnumerationDefaultValueProc ||
        !ps2->setEnumerationValueProc) {
        return false;
    }

    TriglavPlugInStringObject cap = nullptr;
    ss->createWithStringIDProc(&cap, item.stringId, host);
    if (!cap) return false;
    const TriglavPlugInInt r =
        ps->addItemProc(prop, item.key, kTriglavPlugInPropertyValueTypeEnumeration,
                        kTriglavPlugInPropertyValueKindDefault, kTriglavPlugInPropertyInputKindDefault,
                        cap, item.accessKey);
    ss->releaseProc(cap);
    if (r != kTriglavPlugInAPIResultSuccess) return false;

    if (!item.enums || item.enumCount <= 0) return false;
    for (int i = 0; i < item.enumCount; i++) {
        TriglavPlugInStringObject ecap = nullptr;
        ss->createWithStringIDProc(&ecap, item.enums[i].stringId, host);
        if (!ecap) return false;
        const TriglavPlugInInt er = ps2->addEnumerationItemProc(prop, item.key, item.enums[i].value, ecap, 0);
        ss->releaseProc(ecap);
        if (er != kTriglavPlugInAPIResultSuccess) return false;
    }

    const TriglavPlugInInt def = (TriglavPlugInInt)item.def;
    ps2->setEnumerationDefaultValueProc(prop, item.key, def);
    ps2->setEnumerationValueProc(prop, item.key, def);
    return true;
}

}  // namespace

bool BuildPanel(TriglavPlugInInt* result, TriglavPlugInServer* server, const PanelSpec& spec,
                TriglavPlugInPropertyCallBackProc callback, TriglavPlugInPtr callbackData) {
    *result = kTriglavPlugInCallResultFailed;
    if (!server) return false;

    TriglavPlugInFilterInitializeRecord* fir = server->recordSuite.filterInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
    if (!fir || !ss || !ps || !fir->setFilterCategoryNameProc || !fir->setFilterNameProc ||
        !fir->setTargetKindsProc || !ss->createWithStringIDProc || !ss->releaseProc ||
        !ps->createProc || !ps->releaseProc || !ps->addItemProc) {
        LogLine("filter init: records missing");
        return false;
    }

    TriglavPlugInStringObject category = nullptr;
    TriglavPlugInStringObject name = nullptr;
    ss->createWithStringIDProc(&category, spec.categoryStringId, server->hostObject);
    ss->createWithStringIDProc(&name, spec.nameStringId, server->hostObject);
    if (!category || !name) {
        if (category) ss->releaseProc(category);
        if (name) ss->releaseProc(name);
        LogLine("filter init: name strings missing");
        return false;
    }

    fir->setFilterCategoryNameProc(server->hostObject, category, 'l');
    fir->setFilterNameProc(server->hostObject, name, 0);
    // 预览是已验证的生产配置，三个滤镜都靠它做实时刷新。
    if (fir->setCanPreviewProc) fir->setCanPreviewProc(server->hostObject, kTriglavPlugInBoolTrue);

    TriglavPlugInInt kinds[2] = {
        kTriglavPlugInFilterTargetKindRasterLayerRGBAlpha,
        kTriglavPlugInFilterTargetKindRasterLayerGrayAlpha,
    };
    fir->setTargetKindsProc(server->hostObject, kinds, 2);

    bool ok = false;
    TriglavPlugInPropertyObject prop = nullptr;
    if (ps->createProc(&prop) == kTriglavPlugInAPIResultSuccess && prop) {
        ok = true;
        for (int i = 0; i < spec.itemCount; i++) {
            const PropItem& item = spec.items[i];
            const bool added = item.kind == PropKind::Enumeration
                ? AddEnumerationItem(ps, ps2, prop, ss, server->hostObject, item)
                : AddDecimalItem(ps, prop, ss, server->hostObject, item);
            if (!added) {
                LogLine("filter init: item add failed at index %d (key=%d)", i, item.key);
                ok = false;
                break;
            }
        }

        // 不调用 setItemStoreValueProc：5.1.1.0 上一打开属性面板就崩（BEX64），
        // 而且会让持久化的值滞后于当前滑杆。参数由 RunFilter 在 Start 之后读。
        if (ok && spec.hostVersion >= 2 && fir->setPropertyProc && fir->setPropertyCallBackProc &&
            callback) {
            fir->setPropertyProc(server->hostObject, prop);
            fir->setPropertyCallBackProc(server->hostObject, callback, callbackData);
        } else if (ok) {
            LogLine("filter init: property callback unavailable, skip");
            ok = false;
        }
        ps->releaseProc(prop);
    }

    ss->releaseProc(category);
    ss->releaseProc(name);

    if (!ok) {
        LogLine("filter init: property setup failed");
        return false;
    }
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("filter registered");
    return true;
}

}  // namespace lilith
