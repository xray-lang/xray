/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts_offers.inc.c - The declarations that an unfinished name can lead to
 */
static uint32_t facts_offered(SourceFacts *f, const XrHirOffer *row) {
    const XrNativeTypeDeclaration *type = row->native_type ? xr_native_declaration_by_id(row->native_type) : NULL;
    if (type && row->native && row->native <= type->member_count)
        return facts_builtin(f, (FactOrigin){.type = type, .member = &type->members[row->native - 1]});
    return row->aspect ? facts_builtin(f, (FactOrigin){.definition = row->definition,
        .aspect = facts_aspect_name(facts_text(f, row->name))}) : facts_declaration(f, row->definition);
}
static void facts_offers(SourceFacts *f) {
    static const uint8_t places[] = {[XR_HIR_OFFER_LOCAL] = XR_XIR_SOURCE_OFFER_LOCAL,
        [XR_HIR_OFFER_MODULE] = XR_XIR_SOURCE_OFFER_MODULE, [XR_HIR_OFFER_LANGUAGE] = XR_XIR_SOURCE_OFFER_LANGUAGE,
        [XR_HIR_OFFER_MEMBER] = XR_XIR_SOURCE_OFFER_MEMBER};
    for (uint32_t i = 0; i < f->view->offer_count; ++i) {
        const XrHirOffer *row = &f->view->offers[i];
        const uint32_t declaration = facts_offered(f, row);
        const char *name = facts_text(f, row->name);
        const bool carried = row->place == XR_HIR_OFFER_MEMBER && row->definition && !row->aspect &&
            facts_def(f, row->definition)->name != row->name;
        XrXirSourceOffer *offer = facts_row(f, &f->offers, sizeof(*offer));
        if (offer)
            *offer = (XrXirSourceOffer){name, declaration, carried ? name : NULL, false,
                (XrXirSourceOfferPlace)places[row->place]};
    }
}
XR_FUNC const XrXirSourceOffers *xr_xir_compile_source_snapshot_offers(const XrXirSourceSnapshot *snapshot) {
    return snapshot && snapshot->offers_ready ? &snapshot->offers : NULL;
}
