/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Every operation of a Map or Set against an ordered list of the same edits.
 */
typedef enum HashValueShape { HASH_NONE, HASH_WORD, HASH_BYTE, HASH_TEXT, HASH_ROW, HASH_CHOICE, HASH_SHAPES } HashValueShape;
enum { HASH_KEYS = 40, HASH_TEXTS = 8 };
typedef struct HashChoice { uint8_t tag; union { int64_t number; XrtManagedHeader *text; } value; } HashChoice;
typedef union HashValue { int64_t word; uint8_t byte; XrtManagedHeader *text; MapRecordRow row; HashChoice choice; } HashValue;
typedef struct HashModel { size_t count, key[HASH_KEYS]; uint32_t value[HASH_KEYS]; } HashModel;
typedef struct HashCase {
    Fixture fixture;
    XrtValueKind key;
    HashValueShape shape;
    XrtValuePlan *key_plan, *value_plan, *type;
    XrtManagedOps *ops;
    XrtManagedHeader *keys[HASH_KEYS][2], *texts[HASH_TEXTS];
} HashCase;

static XrtValuePlan *hash_choice_plan(XrtBillingOwner *billing) {
    XrtValuePlan *number = inline_array_leaf(billing, XRT_VALUE_I64, sizeof(int64_t), _Alignof(int64_t), false);
    XrtValuePlan *text = inline_array_leaf(billing, XRT_VALUE_STRING, sizeof(XrtManagedHeader *),
        _Alignof(XrtManagedHeader *), true);
    const size_t payload = offsetof(HashChoice, value);
    const XrtValueSlotSpec fields[] = {{.type=number, .offset=payload}, {.type=text, .offset=payload}};
    const XrtValueSumVariantSpec variants[] = {{0, 0}, {0, 1}, {1, 1}};
    const XrtValuePlanSpec shape = {.kind=XRT_VALUE_SUM, .size=sizeof(HashChoice), .alignment=_Alignof(HashChoice),
        .dynamic_owners=true, .fields=fields, .field_count=2,
        .sum={.tag_size=1, .payload_offset=payload, .variants=variants, .variant_count=3}};
    XrtValuePlan *plan = NULL;
    OK(xrt_value_plan_new(billing, &shape, &plan));
    xrt_value_plan_drop(number);
    xrt_value_plan_drop(text);
    return plan;
}
static XrtValuePlan *hash_unit_enum_plan(XrtBillingOwner *billing, size_t count) {
    XrtValueSumVariantSpec variants[HASH_KEYS] = {{0, 0}};
    const XrtValuePlanSpec shape = {.kind=XRT_VALUE_SUM, .size=1, .alignment=1,
        .sum={.tag_size=1, .payload_offset=1, .variants=variants, .variant_count=count}};
    XrtValuePlan *plan = NULL;
    OK(xrt_value_plan_new(billing, &shape, &plan));
    return plan;
}
static XrtValuePlan *hash_value_plan_new(XrtBillingOwner *billing, HashValueShape shape) {
    switch (shape) {
    case HASH_WORD: return inline_array_leaf(billing, XRT_VALUE_I64, 8, 8, false);
    case HASH_BYTE: return inline_array_leaf(billing, XRT_VALUE_BOOL, 1, 1, false);
    case HASH_TEXT: return inline_array_leaf(billing, XRT_VALUE_STRING, 8, 8, true);
    case HASH_ROW: return map_record_row_plan(billing, "label");
    case HASH_CHOICE: return hash_choice_plan(billing);
    default: return NULL;
    }
}
static size_t hash_key_count(const HashCase *test) { return test->key == XRT_VALUE_BOOL ? 2 : HASH_KEYS; }
/* Two words for one key: equal text in two objects, both zeros, two NaNs. */
static uint64_t hash_key_word(const HashCase *test, size_t key, unsigned copy) {
    if (test->key == XRT_VALUE_STRING) return (uint64_t)(uintptr_t)test->keys[key][copy];
    if (test->key == XRT_VALUE_F64) {
        if (key == 1) return copy ? UINT64_C(0x7ff8000000000001) : UINT64_C(0xfff8000000000000);
        double number = key ? (double)key * 0.5 : copy ? -0.0 : 0.0;
        uint64_t bits;
        memcpy(&bits, &number, sizeof(bits));
        return bits;
    }
    if (test->key == XRT_VALUE_I64) return (uint64_t)((int64_t)key * (key % 2 ? -1000003 : 8));
    return key;
}
static const void *hash_value_make(const HashCase *test, uint32_t seed, HashValue *value) {
    *value = (HashValue){0};
    XrtManagedHeader *text = test->texts[seed % HASH_TEXTS];
    switch (test->shape) {
    case HASH_WORD: value->word = -(int64_t)seed; break;
    case HASH_BYTE: value->byte = seed & 1; break;
    case HASH_TEXT: value->text = text; break;
    case HASH_ROW: value->row = (MapRecordRow){text, seed}; break;
    case HASH_CHOICE:
        value->choice.tag = (uint8_t)(seed % 3);
        if (seed % 3 == 1) value->choice.value.number = seed;
        if (seed % 3 == 2) value->choice.value.text = text;
        break;
    default: return NULL;
    }
    return value;
}
static bool hash_value_is(const HashCase *test, const void *stored, uint32_t seed) {
    HashValue value;
    (void)hash_value_make(test, seed, &value);
    switch (test->shape) {
    case HASH_WORD: return !memcmp(stored, &value.word, sizeof(value.word));
    case HASH_BYTE: return !memcmp(stored, &value.byte, 1);
    case HASH_TEXT: return !memcmp(stored, &value.text, sizeof(value.text));
    case HASH_ROW: return !memcmp(stored, &value.row, sizeof(value.row));
    case HASH_CHOICE: return ((const HashChoice *)stored)->tag == value.choice.tag && (!value.choice.tag ||
        ((const HashChoice *)stored)->value.number == value.choice.value.number);
    default: return stored != NULL;
    }
}
static size_t hash_model_find(const HashModel *model, size_t key) {
    size_t i = 0;
    while (i < model->count && model->key[i] != key) ++i;
    return i;
}
static void hash_model_edit(HashModel *model, XrtMapUpdateKind operation, size_t key, uint32_t value) {
    size_t at = hash_model_find(model, key);
    if (operation == XRT_MAP_UPDATE_CLEAR) model->count = 0;
    else if (operation == XRT_MAP_UPDATE_SET) {
        if (at == model->count) model->key[model->count++] = key;
        model->value[at] = value;
    } else if (at != model->count) {
        for (--model->count; at < model->count; ++at) {
            model->key[at] = model->key[at + 1];
            model->value[at] = model->value[at + 1];
        }
    }
}
static size_t hash_key_index(const HashCase *test, uint64_t word) {
    for (size_t key = 0; key < hash_key_count(test); ++key)
        if (hash_key_word(test, key, 0) == word || hash_key_word(test, key, 1) == word) return key;
    return SIZE_MAX;
}
static void hash_check(const HashCase *test, const XrtManagedHeader *owner, const HashModel *model) {
    CHECK(xrt_hash_matches(owner, test->type) && ((const XrtHashBacking *)owner)->length == model->count);
    for (size_t i = 0; i < model->count; ++i) {
        uint64_t word = 0;
        const void *value = xrt_hash_at(owner, i, &word);
        CHECK(hash_key_index(test, word) == model->key[i] && hash_value_is(test, value, model->value[i]));
    }
    for (size_t key = 0; key < hash_key_count(test); ++key) {
        size_t at = hash_model_find(model, key);
        const void *value = xrt_hash_find(owner, hash_key_word(test, key, (unsigned)(key % 2)));
        CHECK(at == model->count ? !value : hash_value_is(test, value, model->value[at]));
    }
}
static XrtManagedStatus hash_case_ops(void *context, XrtManagedOps **ops) {
    *ops = ((HashCase *)context)->ops;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus hash_case_update(HashCase *test, size_t slot, const XrtHashUpdate *update, bool *removed) {
    const XrtHashResolver resolver = {hash_case_ops, test};
    return xrt_hash_update_place((XrtPlace){.frame=test->fixture.frame, .slot=slot, .nulls=XRT_PLACE_NONNULL},
        update, &resolver, removed);
}
static void hash_case_init(HashCase *test, XrtValueKind key, HashValueShape shape) {
    *test = (HashCase){.key=key, .shape=shape};
    fixture_init(&test->fixture, SIZE_MAX);
    XrtBillingOwner *billing = test->fixture.billing;
    const bool text = key == XRT_VALUE_STRING;
    const size_t size = key == XRT_VALUE_BOOL ? 1 : 8;
    test->key_plan = key == XRT_VALUE_SUM ? hash_unit_enum_plan(billing, HASH_KEYS) :
        inline_array_leaf(billing, key, size, size, text);
    test->value_plan = hash_value_plan_new(billing, shape);
    const size_t owned = 0;
    const XrtValuePlanSpec type = {.kind=test->value_plan ? XRT_VALUE_MAP : XRT_VALUE_SET,
        .size=sizeof(XrtManagedHeader *), .alignment=_Alignof(XrtManagedHeader *),
        .owned_offsets=&owned, .owned_count=1, .element=test->value_plan ? test->value_plan : test->key_plan,
        .key=test->value_plan ? test->key_plan : NULL};
    OK(xrt_value_plan_new(billing, &type, &test->type));
    OK(xrt_hash_ops_bind(billing, test->type, &test->ops));
    char bytes[16];
    for (size_t i = 0; text && i < HASH_KEYS * 2; ++i) {
        int length = snprintf(bytes, sizeof(bytes), "key %zu", i / 2);
        OK(xrt_string_backing_create(&test->fixture.types, bytes, (size_t)length, 0, &test->keys[i / 2][i % 2]));
    }
    for (size_t i = 0; i < HASH_TEXTS; ++i)
        OK(xrt_string_backing_create(&test->fixture.types, "value", 5, 0, &test->texts[i]));
}
static void hash_case_done(HashCase *test) {
    for (size_t slot = 0; slot < 4; ++slot) OK(xrt_managed_slot_drop(test->fixture.frame, slot));
    for (size_t i = 0; i < HASH_KEYS * 2; ++i) {
        CHECK(!test->keys[i / 2][i % 2] || xr_signed_rc_read(&test->keys[i / 2][i % 2]->references) == 1);
        xrt_managed_drop(test->keys[i / 2][i % 2]);
    }
    for (size_t i = 0; i < HASH_TEXTS; ++i) {
        CHECK(xr_signed_rc_read(&test->texts[i]->references) == 1);
        xrt_managed_drop(test->texts[i]);
    }
    xrt_managed_ops_drop(test->ops);
    xrt_value_plan_drop(test->type);
    if (test->value_plan) xrt_value_plan_drop(test->value_plan);
    xrt_value_plan_drop(test->key_plan);
    fixture_done(&test->fixture);
}
static void hash_columns(HashCase *test, const HashModel *model) {
    const XrtManagedHeader *owner = borrow(&test->fixture, 0);
    XrtHashColumn keys = {.keys=true, .kind=XRT_BACKING_ARRAY_COUNT, .types=&test->fixture.types};
    XrtHashColumn values = {.kind=XRT_BACKING_ARRAY_COUNT, .types=&test->fixture.types};
    if (test->key == XRT_VALUE_STRING) keys.kind = XRT_BACKING_ARRAY_STRING;
    else if (test->key == XRT_VALUE_I64) keys.kind = XRT_BACKING_ARRAY_I64;
    else if (test->key == XRT_VALUE_F64) keys.kind = XRT_BACKING_ARRAY_F64;
    else if (test->key == XRT_VALUE_BOOL) keys.kind = XRT_BACKING_ARRAY_BOOL;
    else OK(xrt_array_backing_inline_bind(test->fixture.billing, test->key_plan, &keys.inline_ops));
    if (test->shape == HASH_WORD) values.kind = XRT_BACKING_ARRAY_I64;
    else if (test->shape == HASH_BYTE) values.kind = XRT_BACKING_ARRAY_BOOL;
    else if (test->shape == HASH_TEXT) values.kind = XRT_BACKING_ARRAY_STRING;
    else if (test->value_plan) OK(xrt_array_backing_inline_bind(test->fixture.billing, test->value_plan, &values.inline_ops));
    OK(SLOT_INTO(test->fixture.frame, 1, xrt_hash_column_create(owner, &keys, &slot_out)));
    if (test->value_plan) OK(SLOT_INTO(test->fixture.frame, 2, xrt_hash_column_create(owner, &values, &slot_out)));
    const XrtManagedHeader *key_array = borrow(&test->fixture, 1);
    const XrtManagedHeader *value_array = test->value_plan ? borrow(&test->fixture, 2) : NULL;
    CHECK(((const XrtArrayBacking *)key_array)->length == model->count);
    OK(SLOT_INTO(test->fixture.frame, 3, xrt_hash_from_arrays(test->ops, key_array, value_array, &slot_out)));
    hash_check(test, borrow(&test->fixture, 3), model);
    xrt_managed_ops_drop(keys.inline_ops);
    xrt_managed_ops_drop(values.inline_ops);
}
static void hash_failed_edits(HashCase *test, const HashModel *model, uint32_t seed) {
    XrtManagedHeader *shared = borrow(&test->fixture, 0);
    CHECK(xrt_managed_retain(shared));
    XrtBillingStats before = xrt_billing_owner_stats(test->fixture.billing);
    HashValue value;
    const XrtHashUpdate update = {XRT_MAP_UPDATE_SET, hash_key_word(test, seed % hash_key_count(test), 0),
        hash_value_make(test, seed, &value)};
    if (xrt_hash_find(shared, update.key) && !test->value_plan) { xrt_managed_drop(shared); return; }
    bool removed = true;
    xrt_billing_owner_fail_after(test->fixture.billing, 0);
    CHECK(hash_case_update(test, 0, &update, &removed) == XRT_MANAGED_OOM && removed);
    xrt_billing_owner_fail_after(test->fixture.billing, SIZE_MAX);
    same_bill(test->fixture.billing, before);
    CHECK(borrow(&test->fixture, 0) == shared);
    hash_check(test, shared, model);
    xrt_managed_drop(shared);
}
static void hash_literals(HashCase *test) {
    HashValue values[4];
    HashModel model = {0};
    const XrtMapLiteralOrigin origins[] = {{1, 1, 2}, {0, 1, 8}, {0, 1, 15}, {0, 1, 20}};
    XrtMapLiteral literal = {.items=origins, .count=3};
    const XrtManagedHeader *spread = borrow(&test->fixture, 0);
    for (size_t i = 0; i < ((const XrtHashBacking *)spread)->length; ++i) {
        uint64_t word = 0;
        (void)xrt_hash_at(spread, i, &word);
        size_t key = hash_key_index(test, word), seed = 0;
        while (!hash_value_is(test, xrt_hash_find(spread, word), (uint32_t)seed)) ++seed;
        hash_model_edit(&model, XRT_MAP_UPDATE_SET, key, (uint32_t)seed);
    }
    XrtHashLiteralInput inputs[] = {{.source.spread=spread},
        {.source.key=hash_key_word(test, 0, 0), .value=hash_value_make(test, 5, &values[1])},
        {.source.key=hash_key_word(test, 1, 0), .value=hash_value_make(test, 6, &values[2])},
        {.source.key=hash_key_word(test, 0, 1), .value=hash_value_make(test, 7, &values[3])}};
    hash_model_edit(&model, XRT_MAP_UPDATE_SET, 0, 5);
    hash_model_edit(&model, XRT_MAP_UPDATE_SET, 1, 6);
    XrtMapLiteralDuplicate duplicate = {0};
    XrtBillingStats before = xrt_billing_owner_stats(test->fixture.billing);
    XrtManagedHeader *made = NULL;
    literal.count = 4;
    CHECK(xrt_hash_literal_create(test->ops, &literal, inputs, &duplicate, &made) == XRT_MANAGED_DUPLICATE_KEY);
    CHECK(!made && duplicate.first == 1 && duplicate.second == 3);
    literal.count = 3;
    xrt_billing_owner_fail_after(test->fixture.billing, 0);
    CHECK(xrt_hash_literal_create(test->ops, &literal, inputs, &duplicate, &made) == XRT_MANAGED_OOM && !made);
    xrt_billing_owner_fail_after(test->fixture.billing, SIZE_MAX);
    same_bill(test->fixture.billing, before);
    OK(SLOT_INTO(test->fixture.frame, 1, xrt_hash_literal_create(test->ops, &literal, inputs, &duplicate, &slot_out)));
    hash_check(test, borrow(&test->fixture, 1), &model);
}
static void hash_table_case(XrtValueKind key, HashValueShape shape) {
    HashCase test;
    hash_case_init(&test, key, shape);
    HashModel model = {0}, snapshot = {0};
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    OK(SLOT_INTO(test.fixture.frame, 0, xrt_hash_literal_create(test.ops, &empty, NULL, &duplicate, &slot_out)));
    XrtManagedHeader *shared = NULL;
    uint32_t state = 12345u + (uint32_t)shape * 77u + (uint32_t)key;
    for (size_t step = 0; step < 1200; ++step) {
        state = state * 1664525u + 1013904223u;
        uint32_t pick = state >> 8;
        XrtMapUpdateKind operation = pick % 97 == 0 ? XRT_MAP_UPDATE_CLEAR :
            pick % 5 < 2 ? XRT_MAP_UPDATE_REMOVE : XRT_MAP_UPDATE_SET;
        size_t entry = (pick / 97) % hash_key_count(&test);
        uint32_t seed = (pick >> 4) % 1000;
        HashValue value;
        const XrtHashUpdate update = {operation, hash_key_word(&test, entry, pick & 1),
            operation == XRT_MAP_UPDATE_SET ? hash_value_make(&test, seed, &value) : NULL};
        bool present = hash_model_find(&model, entry) != model.count, removed = !present;
        OK(hash_case_update(&test, 0, &update, &removed));
        CHECK(removed == (operation == XRT_MAP_UPDATE_REMOVE && present));
        hash_model_edit(&model, operation, entry, seed);
        if (step % 7 == 0) hash_check(&test, borrow(&test.fixture, 0), &model);
        if (step % 61 == 0) {
            if (shared) hash_check(&test, shared, &snapshot);
            xrt_managed_drop(shared);
            shared = borrow(&test.fixture, 0);
            CHECK(xrt_managed_retain(shared));
            snapshot = model;
        }
        if (step % 101 == 0) hash_failed_edits(&test, &model, seed);
    }
    if (shared) hash_check(&test, shared, &snapshot);
    xrt_managed_drop(shared);
    hash_check(&test, borrow(&test.fixture, 0), &model);
    hash_columns(&test, &model);
    hash_literals(&test);
    hash_case_done(&test);
}
static void hash_tables(void) {
    const XrtValueKind keys[] = {XRT_VALUE_STRING, XRT_VALUE_I64, XRT_VALUE_F64, XRT_VALUE_BOOL, XRT_VALUE_SUM};
    for (size_t key = 0; key < sizeof(keys) / sizeof(*keys); ++key)
        for (HashValueShape shape = HASH_NONE; shape < HASH_SHAPES; ++shape) hash_table_case(keys[key], shape);
}
