/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_offers.h - What an unfinished name of a source text can become
 */
#ifndef XXIR_SOURCE_OFFERS_H
#define XXIR_SOURCE_OFFERS_H
#include "xxir_source_query.h"

/* From the nearest to the farthest. A member is asked for by its owner. */
typedef enum XrXirSourceOfferPlace {
    XR_XIR_SOURCE_OFFER_LOCAL, XR_XIR_SOURCE_OFFER_MODULE, XR_XIR_SOURCE_OFFER_LANGUAGE, XR_XIR_SOURCE_OFFER_MEMBER
} XrXirSourceOfferPlace;
typedef struct XrXirSourceOffer {
    const char *name; /* what to write */
    uint32_t declaration; /* what it then means; zero when nothing declares it */
    const char *member; /* as in a reference: the member that the declaration carries out */
    bool of_object;
    XrXirSourceOfferPlace place;
} XrXirSourceOffer;
typedef struct XrXirSourceOffers {
    const XrXirSourceOffer *items;
    uint32_t count;
} XrXirSourceOffers;
/* NULL without a name to complete. The rows belong to the snapshot. */
XR_FUNC const XrXirSourceOffers *xr_xir_compile_source_snapshot_offers(const XrXirSourceSnapshot *);
#endif // XXIR_SOURCE_OFFERS_H
