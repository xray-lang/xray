"""Consume complete Source F64 text in generated C and public String clients."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lir'))
from test_lir_carriers_native import _f64_profile, _f64_reject, _f64_options
from test_lir_owned_string import frame_observer_source

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.toolchain import (add_native_sanitizers, archive_link_arguments, native_c11_options,
                                native_sanitizer_flags)


def vectors(source):
    path = source / 'tests/unit/xir/xir_float_format_vectors.def'
    data = path.read_bytes()
    assert hashlib.sha256(data.replace(b'\r\n', b'\n')).hexdigest() == '9840d237849bd7232bdba37beeec7b850c1637fcf2b37573f6109a5b0c32f20e'
    rows = re.findall(r'^XIR_FLOAT_FORMAT\(64, UINT64_C\(0x([0-9a-f]{16})\), "([^"]+)"\)',
                      data.decode('ascii'), re.M)
    assert len(rows) == 290
    return ''.join('{UINT64_C(0x' + bits + '),' + json.dumps(text) + '},\n' for bits, text in rows)


def adapter(public=False, cpp=False):
    text = '#include "xray_native_runtime.h"\n#include "xray_native_values.h"\n#include <string.h>\n#include <stdlib.h>\n#include <fenv.h>\n'
    text += ('#ifdef __cplusplus\nextern "C" int f64_text_matches(const XrtManagedHeader *,const char *,int);\n'
             '#else\nint f64_text_matches(const XrtManagedHeader *,const char *,int);\n#endif\n')
    if public:
        text += ('#include <type_traits>\nstatic_assert(std::is_same<decltype(&xrt_native_string_f64_create),'
                 'XrtManagedHeader *(*)(XrtExec *,uint64_t,uint32_t)>::value,"public text ABI");\n' if cpp else
                 '_Static_assert(_Generic(&xrt_native_string_f64_create,XrtManagedHeader *(*)(XrtExec *,uint64_t,uint32_t):1,default:0),"public text ABI");\n')
        text += 'const XrtSourceMap xrt_standalone_source_map={NULL,0,NULL,0};\n'
    else:
        text += ('typedef XrtManagedHeader *(*Text)(uint64_t);\nextern Text f64_text_get(void);\n'
                 'extern const XrtSourceMap *f64_text_source_map(void);\n')
    text += r'''
#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#define CONTROL_CASES 4u
#else
#define CONTROL_CASES 1u
#endif
#ifdef __cplusplus
#define HOME_ALIGNMENT alignof(XrtManagedHeader *)
#else
#define HOME_ALIGNMENT _Alignof(XrtManagedHeader *)
#endif
#if defined(__clang__)
#pragma STDC FENV_ACCESS ON
#elif defined(_MSC_VER)
#pragma fenv_access(on)
#endif
typedef struct Witness { uint64_t bits; const char *text; } Witness;
static const Witness rows[]={
#include "vectors.h"
};
static int environment_matches(int round,unsigned control){
 if(fegetround()!=round)return 0;
#if CONTROL_CASES == 4u
 if((_mm_getcsr() & ~0x3fu)!=(control & ~0x3fu))return 0;
#else
 (void)control;
#endif
 return 1;
}
static void invoke(void *data){
 const Witness *row=(const Witness *)data;
 static const size_t offsets[1]={0};
 XrtManagedFrameSpec spec;memset(&spec,0,sizeof(spec));
 spec.slot_count=1;spec.payload_size=sizeof(XrtManagedHeader *);
 spec.payload_alignment=HOME_ALIGNMENT;spec.owned_offsets=offsets;
 XrtManagedRoot *root=xrt_native_managed_root(0);XrtManagedFrame *frame=NULL;void *payload=NULL;
 if(xrt_managed_frame_enter_payload(root,&spec,&frame,&payload)!=XRT_MANAGED_OK)abort();
 XrtManagedHeader **home=(XrtManagedHeader **)payload;
'''
    if public:
        text += (' { XrtManagedHeader *made=xrt_native_string_f64_create(xrt_exec_boundary(),row->bits,0);\n'
                 '   if(!made)abort(); xrt_managed_home_store(home,made); }\n')
    else:
        text += (' { XrtManagedHeader *made=f64_text_get()(row->bits);\n'
                 '   if(!made)abort(); xrt_managed_home_store(home,made); }\n')
    text += (' XrtManagedHeader *value=*home;\n'
             f' if(!value || !f64_text_matches(value,row->text,{0 if public else 1}))abort();\n'
             ' xrt_managed_home_clear(home);\n'
             ' if(*home || xrt_managed_frame_leave(root,frame)!=XRT_MANAGED_OK)abort();\n}\n')
    text += r'''
int main(void){
 const int rounds[]={FE_TONEAREST};
 fenv_t original;if(fegetenv(&original))return 1;
#if CONTROL_CASES == 4u
 unsigned original_control=_mm_getcsr();
#endif
 for(unsigned round=0;round<1;++round)for(unsigned mode=0;mode<1;++mode){
  if(fesetround(rounds[round]) || feclearexcept(FE_ALL_EXCEPT) || feraiseexcept(FE_DIVBYZERO|FE_INEXACT))return 2;
  unsigned control=0;
#if CONTROL_CASES == 4u
  control=(_mm_getcsr()&~0x8040u) | ((mode&1)?0x8000u:0) | ((mode&2)?0x40u:0);
  _mm_setcsr(control);
#endif
  for(unsigned i=0;i<sizeof(rows)/sizeof(rows[0]);++i)for(unsigned run=0;run<2;++run){
'''
    if public:
        text += ('   Witness row=rows[i];\n'
                 '   xrt_run_standalone(&xrt_standalone_source_map,invoke,&row,0, NULL);\n')
    else:
        text += ('   Witness row=rows[i];\n'
                 '   xrt_run_standalone(f64_text_source_map(),invoke,&row,0, NULL);\n')
    text += r'''
   if(!environment_matches(rounds[round],control))return 5;
  }
 }
 if(fesetenv(&original))return 6;
#if CONTROL_CASES == 4u
 _mm_setcsr(original_control);
#endif
 return 0;
}
'''
    return text


def main():
    parser = argparse.ArgumentParser()
    for name in ('driver', 'pipeline-driver', 'compiler', 'cxx-compiler', 'source-root', 'include', 'work'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--library', type=Path, nargs='+', required=True)
    parser.add_argument('--kind', choices=('msvc', 'gnu'), required=True)
    parser.add_argument('--msvc-runtime', default='MultiThreaded')
    add_native_sanitizers(parser)
    args = parser.parse_args()
    sanitizer_flags, sanitizer_libs = native_sanitizer_flags(args)
    if args.asan:
        sanitizer_flags.append('/Zi' if args.kind == 'msvc' else '-g')
    args.work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix='text-', dir=args.work)).resolve()
    records = []

    def run(name, command, folder=work):
        result = subprocess.run(list(map(str, command)), cwd=folder, capture_output=True, timeout=30)
        (folder / (name + '.stdout')).write_bytes(result.stdout)
        (folder / (name + '.stderr')).write_bytes(result.stderr)
        records.append(dict(name=name, command=list(map(str, command)), cwd=str(folder), exit=result.returncode))
        (work / 'commands.json').write_text(json.dumps(records, indent=2) + '\n', encoding="utf-8")
        assert result.returncode == 0 and not result.stderr, (name, work)
        return result.stdout

    observation = json.loads(run('source', [args.driver, '--f64-text-c', work]))
    assert all(observation[key] == value for key, value in
               dict(sourceBytes=138, oracleBytes=24, independentVectors=290, rbcEntries=580).items())
    assert observation['callee'] > 0
    source = args.source_root / 'tests/lir/programs/f64-text.xr'
    before = source.read_bytes()
    assert hashlib.sha256(before.replace(b'\r\n', b'\n')).hexdigest() == '89807d8c49e885d01b35402c03697496dafef7d1f5ef41ba86f4dac8d486e43f'
    expected = b'v=3.5\n-0.0\ninf -inf nan\n'
    (work / 'vectors.h').write_text(vectors(args.source_root), encoding='ascii')
    (work / 'gateway.c').write_text('#include <stdlib.h>\n#include <string.h>\n#include "whole.c"\n'
        'typedef XrtManagedHeader *(*Text)(uint64_t);\n'
        'typedef XrtManagedHeader *(*Worker)(double);\n'
        f'_Static_assert(_Generic(&xrl_f{observation["callee"]},Worker:1,default:0),"Source text ABI");\n'
        'static XrtManagedHeader *from_bits(uint64_t bits){\n'
        ' double input;memcpy(&input,&bits,sizeof(input));\n'
        f' return xrl_f{observation["callee"]}(input);}}\n'
        'Text f64_text_get(void){return from_bits;}\n'
        'const XrtSourceMap *f64_text_source_map(void){return &xrt_standalone_source_map;}\n', encoding='ascii')
    (work / 'adapter.c').write_text(adapter(), encoding='ascii')
    witness = work / 'text-witness.c'
    witness.write_text('#include "xray_native_string_value.h"\n#include <string.h>\n'
        'int f64_text_matches(const XrtManagedHeader *header,const char *expected,int prefix){\n'
        ' const XrtStringBacking *value=(const XrtStringBacking *)header;size_t length=strlen(expected);\n'
        ' if(!value || value->length!=length+(prefix?2u:0u))return 0;\n'
        ' return (!prefix || !memcmp(value->bytes,"v=",2)) &&\n'
        '        !memcmp(value->bytes+(prefix?2:0),expected,length);}\n', encoding='ascii')

    def options(cpp=False):
        if args.kind == 'msvc':
            crt = {'MultiThreaded': '/MT', 'MultiThreadedDebug': '/MTd',
                   'MultiThreadedDLL': '/MD', 'MultiThreadedDebugDLL': '/MDd'}[args.msvc_runtime]
            mode = ['/std:c++17'] if cpp else native_c11_options(args.compiler, driver=args.kind)
            flags = ['/nologo', *mode, '/W4', '/WX', '/utf-8', crt, '/O2',
                     '/I' + str(args.include), '/I' + str(work)]
            flags += _f64_options(args.compiler, args.kind)
            if 'clang' not in args.compiler.name.lower():
                # This input deliberately produces IEEE infinities and NaN by
                # dividing by zero. Keep every other warning fatal.
                flags += ['/wd4723']
            flags += ['/clang:-fno-lto'] if 'clang' in args.compiler.name.lower() else ['/GL-']
            if cpp: flags += ['/EHsc']
            return flags + sanitizer_flags
        return ['-std=c++17' if cpp else '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic', '-O2', '-fno-lto', '-ffp-contract=off',
                '-I' + str(args.include), '-I' + str(work), *sanitizer_flags]

    def compile_command(compiler, flags, path, obj):
        return [compiler, *flags, '/c', path, '/Fo:' + str(obj)] if args.kind == 'msvc' else [compiler, *flags, '-c', path, '-o', obj]

    flags = options()
    profile = _f64_profile(args.compiler, args.kind, flags, work)
    result = dict(observation=observation, profile=profile, sourceSHA256=hashlib.sha256(before).hexdigest(),
                  oracleHex=expected.hex(), sourceRbcEntries=580)
    if not profile['supported']:
        obj = work / 'rejected.obj'
        result.update(state='UNSUPPORTED_TARGET_REJECTED', nativePayloadVectorsExecuted=0,
            rejection=_f64_reject(compile_command(args.compiler, flags, work / 'gateway.c', obj),
                                  work, profile['expectedGuard'], obj))
        (work / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding="utf-8")
        return

    def native(name, sources, cpp=False, expected_stdout=b'', private=False):
        compiler = args.cxx_compiler if cpp else args.compiler
        flags = options(cpp)
        if private:
            flags += [('/I' if args.kind == 'msvc' else '-I') + str(args.source_root / 'src')]
            if args.kind == 'msvc':
                flags += ['/D_CRT_SECURE_NO_WARNINGS', '/D_CRT_NONSTDC_NO_WARNINGS']
        objects = []
        for i, path in enumerate(sources):
            obj = work / (name + str(i) + ('.obj' if args.kind == 'msvc' else '.o'))
            source_cpp = cpp and path.suffix == '.cpp'
            source_compiler = args.cxx_compiler if source_cpp else args.compiler
            source_flags = options(source_cpp)
            if private:
                source_flags += [('/I' if args.kind == 'msvc' else '-I') + str(args.source_root / 'src')]
                if args.kind == 'msvc':
                    source_flags += ['/D_CRT_SECURE_NO_WARNINGS', '/D_CRT_NONSTDC_NO_WARNINGS']
            run('compile-' + name + str(i), compile_command(source_compiler, source_flags, path, obj))
            objects.append(obj)
        executable = work / (name + ('.exe' if args.kind == 'msvc' else ''))
        link_flags = [flag for flag in flags if flag != '/EHsc']
        command = [compiler, *link_flags, *objects, *archive_link_arguments(args.library, driver=args.kind)]
        command += ['/Fe:' + str(executable), '/link', '/INCREMENTAL:NO', *sanitizer_libs] if args.kind == 'msvc' else [
            ('-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'),
            '-lm', '-pthread', '-o', executable]
        run('link-' + name, command)
        assert run('run-' + name, [executable]) == expected_stdout

    def normal_frame_observer(generated, name):
        observer = work / ('normal-frame-' + name + '.c')
        observer.write_text(frame_observer_source(generated, watch_f64=True), encoding='ascii')
        native('normal-frame-' + name, [observer], expected_stdout=expected * 2, private=True)

    native('local', [work / 'gateway.c', work / 'adapter.c', witness])
    for cpp in (False, True):
        path = work / ('public.cpp' if cpp else 'public.c')
        path.write_text(adapter(True, cpp), encoding='ascii')
        native('public-cpp17' if cpp else 'public-c11', [path, witness], cpp)
    main_c = work / 'main.c'
    main_c.write_text('#include <stdint.h>\nextern int64_t xray_lir_entry(void);\n'
                      'int main(void){if(xray_lir_entry()!=0)return 1;return xray_lir_entry()!=0;}\n', encoding='ascii')
    for mode in ('raw', 'sccp', 'inline', 'sccp-inline-inline-sccp'):
        output = work / (mode + '.c')
        assert run('source-' + mode, [args.pipeline_driver, source, mode, output,
            work / (mode + '.json'), '0', '2', 'normal']) == expected * 2
        native(mode, [output, main_c], expected_stdout=expected * 2)
        normal_frame_observer(output, mode)
    spill_source = args.source_root / 'tests/lir/programs/f64-text-spill.xr'
    spill_before = spill_source.read_bytes()
    spill_modes = []
    for mode in ('raw', 'sccp', 'inline', 'sccp-inline-inline-sccp'):
        name = 'spill-' + mode
        output = work / (name + '.c')
        receipt = work / (name + '.json')
        assert run('source-' + name, [args.pipeline_driver, spill_source, mode, output,
            receipt, '0', '2', 'normal']) == b'1080\n1080\n'
        facts = json.loads(receipt.read_text(encoding="utf-8"))
        assert facts['rbc_registers_max'] <= 255 and facts['rbc_reference_spills'] == 0 and facts['rbc_spills'] > 0
        assert facts['rbc_string_owned_homes'] > 255
        assert facts['rbc_string_owner_slots'] <= facts['rbc_string_owned_homes']
        assert facts['rbc_frame_owner_slots'] >= facts['rbc_string_owner_slots']
        assert facts['rbc_frame_payload_bytes'] > 0
        native(name, [output, main_c], expected_stdout=b'1080\n1080\n')
        spill_modes.append(dict(mode=mode, registers=facts['rbc_registers_max'],
                               spills=facts['rbc_spills'], referenceSpills=facts['rbc_reference_spills'],
                               stringOwnedHomes=facts['rbc_string_owned_homes'], stringOwnerSlots=facts['rbc_string_owner_slots'],
                               framePayloadBytes=facts['rbc_frame_payload_bytes']))
    assert spill_source.read_bytes() == spill_before
    fast = [x for x in flags if x not in _f64_options(args.compiler, args.kind)] + (['/fp:fast'] if args.kind == 'msvc' else ['-ffast-math'])
    rejected = work / 'fast.obj'
    result['fastRejection'] = _f64_reject(compile_command(args.compiler, fast, work / 'gateway.c', rejected),
        work, 'F64_TRANSPORT_REQUIRES_NONFAST_FLOATING_POINT_MODE', rejected)
    assert source.read_bytes() == before
    result.update(state='PASS', independentVectors=290, roundingModes=1, controlCases=1,
                  entriesPerImage=2, fullSourceModes=4, publicClients=2, installedClients=0,
                  normalFrameModes=4, negativeZeroFactoryPerEntry=1, preDrainOwnerEmpty=True, preDrainBillingBaseline=True,
                  typedSpillModes=spill_modes, typedSpillSourceSHA256=hashlib.sha256(spill_before).hexdigest(),
                  boundary='Public clients use this build closure; official installed/moved component is separate.')
    (work / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding="utf-8")
    print(work)


if __name__ == '__main__':
    main()
