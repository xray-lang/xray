"""Exercise an actual generated Header MOVE edge helper against live frames."""

from pathlib import Path
import re


def _helper(emitted):
    """The first edge helper that moves exactly one Header between slots."""
    for match in re.finditer(
            r"static\s+XrtManagedStatus\s+(xrl_edge_(\d+)_\d+_\d+)\s*\(\s*"
            r"XrtManagedFrame\s*\*\s*frame\s*,\s*void\s*\*\s*payload\s*,\s*"
            r"const\s+XrtPlacePublication\s*\*\s*scalars\s*\)\s*\{(.*?)\n\}", emitted, re.DOTALL):
        helper, function, body = match.groups()
        loads = re.findall(r"XrtManagedHeader \*xrl_move_(\d+) = \*\(XrtManagedHeader \*\*\)\(xrl_bytes \+ (\d+)\);",
                           body)
        stores = re.findall(r"\*\(XrtManagedHeader \*\*\)\(xrl_bytes \+ (\d+)\) = xrl_move_(\d+);", body)
        if len(loads) == 1 and len(stores) == 1 and 'xrl_copy_' not in body and 'xrl_row_' not in body:
            return helper, function, body, int(loads[0][1]), int(stores[0][0])
    raise ValueError("generated C has no single Header MOVE edge helper")


def header_edge_paranoid(generated):
    """Paranoid builds check that the edge's target is empty before writing it."""
    _, _, body, _, target = _helper(Path(generated).read_text(encoding="utf-8"))
    return f"if (*(XrtManagedHeader **)(xrl_bytes + {target})) return XRT_MANAGED_ARGUMENT;" in body


HEADER_OBSERVER = r'''
enum HeaderMode { MOVE, SCALAR_PUBLICATION, OTHER_FRAME, OCCUPIED_TARGET, HEADER_MODE_COUNT };
static XrtManagedHeader *observed_owner(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner=NULL;
    REQUIRE(xrt_managed_slot_borrow(frame,slot,&owner)==XRT_MANAGED_OK);
    return owner;
}
static void same_storage(XrtBillingStats before, XrtBillingStats after) {
    REQUIRE(before.bytes==after.bytes && before.blocks==after.blocks);
}
static XrtManagedHeader *create_array(const XrtManagedFrameLocations *view,
    const XrtBackingTypes *types, size_t slot, int64_t key) {
    XrtManagedHeader *made=NULL;
    REQUIRE(xrt_array_backing_i64_create(types,&key,1,1,&made)==XRT_MANAGED_OK);
    REQUIRE(xrt_managed_slot_replace(view->frame,slot,&made)==XRT_MANAGED_OK);
    return observed_owner(view->frame,slot);
}
typedef struct HeaderPublication {
    const XrtManagedFrameLocations *view;
    XrtManagedHeader *incoming;
    size_t count;
} HeaderPublication;
/* Scalars publish once, after the owner is already in its target. */
static void published(void *context) {
    HeaderPublication *publication=context;
    REQUIRE(!observed_owner(publication->view->frame,observed_slots[0]) &&
        observed_owner(publication->view->frame,observed_slots[1])==publication->incoming);
    ++publication->count;
}
static void run_header_mode(enum HeaderMode mode) {
    XrtBillingOwner *billing=NULL;
    REQUIRE(xrt_billing_owner_new(NULL,SIZE_MAX,&billing)==XRT_MANAGED_OK);
    XrtBillingStats empty=xrt_billing_owner_stats(billing);
    XrtBackingTypes types={0}; REQUIRE(xrt_backing_types_init(billing,&types)==XRT_MANAGED_OK);
    XrtManagedRoot *root=NULL; REQUIRE(xrt_managed_root_new(billing,&root)==XRT_MANAGED_OK);
    XrtManagedFrameLocations view={0},other={0};
    REQUIRE(xrt_managed_frame_enter_locations(root,observed_frame_spec(),&view)==XRT_MANAGED_OK);
    XrtManagedHeader *incoming=create_array(&view,&types,observed_slots[0],11);
    REQUIRE(incoming);
    int32_t references=atomic_load(&incoming->references);
    XrtManagedHeader *occupant=NULL;
    if (mode==OCCUPIED_TARGET) REQUIRE((occupant=create_array(&view,&types,observed_slots[1],22))!=NULL);
    XrtManagedHeader *other_owner=NULL; int32_t other_references=0;
    if (mode==OTHER_FRAME) {
        REQUIRE(xrt_managed_frame_enter_locations(root,observed_frame_spec(),&other)==XRT_MANAGED_OK);
        REQUIRE(other.frame!=view.frame && other.payload!=view.payload);
        other_owner=create_array(&other,&types,observed_slots[0],44);
        other_references=atomic_load(&other_owner->references);
    }
    HeaderPublication publication={&view,incoming,0};
    XrtPlacePublication scalars={published,&publication};
    XrtBillingStats before=xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing,0);
    XrtManagedStatus status=observed_helper(view.frame,view.payload,mode==SCALAR_PUBLICATION ? &scalars : NULL);
    XrtBillingStats after=xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing,SIZE_MAX);
    REQUIRE(after.allocations==before.allocations && atomic_load(&incoming->references)==references);
    same_storage(before,after);
    if (mode==OCCUPIED_TARGET) {
        /* Only paranoid builds check: a verified plan never hands an edge an
         * occupied target, and the check changes nothing. */
        REQUIRE(status==XRT_MANAGED_ARGUMENT && observed_owner(view.frame,observed_slots[0])==incoming &&
            observed_owner(view.frame,observed_slots[1])==occupant);
    } else {
        REQUIRE(status==XRT_MANAGED_OK && !observed_owner(view.frame,observed_slots[0]) &&
            observed_owner(view.frame,observed_slots[1])==incoming);
    }
    REQUIRE(!*view.busy && publication.count==(mode==SCALAR_PUBLICATION ? 1u : 0u));
    if (mode==OTHER_FRAME)
        REQUIRE(observed_owner(other.frame,observed_slots[0])==other_owner &&
            atomic_load(&other_owner->references)==other_references && !observed_owner(other.frame,observed_slots[1]));
    REQUIRE(xrt_managed_root_destroy(&root)==XRT_MANAGED_OK && !root);
    xrt_backing_types_drop(&types);
    XrtBillingStats final=xrt_billing_owner_stats(billing); same_storage(empty,final);
    printf("{\"mode\":%u,\"status\":%u,\"publication\":%zu,\"allocationDelta\":%zu,"
        "\"bytes\":%zu,\"blocks\":%zu,\"controlBytes\":%zu,\"controlBlocks\":%zu}\n",
        (unsigned)mode,(unsigned)status,publication.count,after.allocations-before.allocations,
        final.bytes,final.blocks,empty.bytes,empty.blocks);
    REQUIRE(fflush(stdout)==0); xrt_billing_owner_drop(billing);
}
int main(void) {
    for (unsigned mode=0;mode<HEADER_MODE_COUNT;++mode)
        if (mode!=OCCUPIED_TARGET || observed_paranoid) run_header_mode((enum HeaderMode)mode);
    return 0;
}
'''


def header_edge_observer_source(generated):
    generated = Path(generated)
    emitted = generated.read_text(encoding="utf-8")
    helper, function, body, source, target = _helper(emitted)
    # A verified edge reads no runtime state: no busy, pending or locations.
    if re.search(r"busy|pending|locations|xrt_place_edge_transfer|xrt_managed_", body):
        raise ValueError("trusted Header edge still consults runtime state")
    owners = re.search(rf"static\s+const\s+size_t\s+xrl_owners_{function}\[\]\s*=\s*\{{(.*?)\}};", emitted, re.DOTALL)
    rows = [None if row.strip() == "SIZE_MAX" else int(re.fullmatch(r"\s*UINT64_C\((\d+)\)\s*", row).group(1))
            for row in owners.group(1).split(",") if row.strip()] if owners else []
    if source == target or source not in rows or target not in rows:
        raise ValueError("Header edge offsets are not two distinct owner slots of its frame")
    slots = [rows.index(source), rows.index(target)]
    text = ('#include "runtime/native/xnative_array_backing.h"\n'
            '#include "runtime/native/xnative_managed_root.h"\n'
            '#include "xray_native_place.h"\n'
            '#include <inttypes.h>\n#include <stdbool.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
            '#define REQUIRE(c) do { if (!(c)) { fprintf(stderr,"Header edge observer line %d: %s\\n",'
            '__LINE__,#c); abort(); } } while (0)\n')
    text += f'#include "{generated.name}"\n'
    text += f'''static const size_t observed_slots[] = {{{slots[0]}, {slots[1]}}};
static const bool observed_paranoid = {"true" if header_edge_paranoid(generated) else "false"};
static const XrtManagedFrameSpec *observed_frame_spec(void) {{ return &xrl_frame_{function}; }}
static XrtManagedStatus observed_helper(XrtManagedFrame *frame, void *payload, const XrtPlacePublication *scalars) {{
    return {helper}(frame,payload,scalars);
}}
'''
    return text + HEADER_OBSERVER
