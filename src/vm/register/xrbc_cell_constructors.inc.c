/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_cell_constructors.inc.c - Each scalar Cell ordinal has one constructor
 */
/* A constructor in a loop starts its Cell again in the same slot, which stays
 * a valid scalar for every handle. That no handle of the last round is still
 * in use is proved where the program is lowered. */
static XrRbcStatus rbc_cell_constructors(const XrRbcFunction *f) {
    bool constructed=false;
    for (size_t pc=0;pc<f->code_count;++pc) constructed|=xr_rbc_word_op(f->code[pc])==XR_RBC_CELL_NEW;
    // Reserved capacity alone grants no live Cell and needs no producer proof.
    // READ/WRITE can legally name a caller-owned ready Cell through raw BITS.
    if (!constructed) return XR_RBC_OK;
    if (!f->cell_count) return XR_RBC_INVALID;
    uint8_t *seen=xr_calloc(f->cell_count,1);
    if (!seen) return XR_RBC_OUT_OF_MEMORY;
    XrRbcStatus status=XR_RBC_OK;
    // Unused ordinals remain unready. A missing constructor never grants
    // runtime authority.
    for (size_t pc=0;status==XR_RBC_OK && pc<f->code_count;++pc) {
        uint32_t word=f->code[pc];
        if (xr_rbc_word_op(word)!=XR_RBC_CELL_NEW) continue;
        uint32_t ordinal=word>>16;
        if (ordinal>=f->cell_count || seen[ordinal] ||
            (f->cell_kinds && f->cell_kinds[ordinal]!=XR_RBC_BITS)) status=XR_RBC_INVALID;
        else seen[ordinal]=1;
    }
    xr_free(seen); return status;
}
