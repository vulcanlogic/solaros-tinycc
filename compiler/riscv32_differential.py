#!/usr/bin/env python3
"""Compare RV32 TinyCC with GCC, including calls across the ILP32F ABI."""
import argparse
import struct
import sys
from pathlib import Path

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32
from unicorn.riscv_const import (UC_RISCV_REG_A0, UC_RISCV_REG_A1, UC_RISCV_REG_A2,
                               UC_RISCV_REG_A3, UC_RISCV_REG_MSTATUS, UC_RISCV_REG_PC,
                               UC_RISCV_REG_RA, UC_RISCV_REG_SP)
from build import HERE, ROOT, CACHE, run

sys.path.insert(0, str(HERE / 'differential'))
from corpus import cases, vectors

# GCC supplies all callbacks and the simulated time service. Both compiled
# versions see the same target ABI, inputs and initialized output storage.
STUB = r'''
#include "diff_abi.h"
#include "solar_os_native_abi.h"
#include "solar_os_native_time_abi.h"
#include "solar_os_native_libc_abi.h"
#include <stdarg.h>
#include <string.h>
void *memcpy(void *d,const void *s,size_t n) {
    unsigned char *a=d; const unsigned char *b=s;
    for(size_t i=0;i<n;i++) a[i]=b[i]; return d;
}
void *memmove(void *d,const void *s,size_t n) {
    unsigned char *a=d; const unsigned char *b=s;
    if(a<b) return memcpy(d,s,n); while(n) {--n; a[n]=b[n];} return d;
}
void *memset(void *d,int v,size_t n) {
    unsigned char *a=d; for(size_t i=0;i<n;i++) a[i]=v; return d;
}
int memcmp(const void *a,const void *b,size_t n) {
    const unsigned char *x=a,*y=b;
    for(size_t i=0;i<n;i++) if(x[i]!=y[i]) return x[i]-y[i]; return 0;
}
size_t strlen(const char *s) { size_t n=0; while(s[n]) n++; return n; }
static int64_t now_us(void) { static int64_t n; return ++n; }
static const solar_os_native_time_api_v1_t clock_api={1,sizeof(clock_api),now_us,0};
static char *decimal(char *p,uint64_t value) {
    char digits[24]; unsigned n=0;
    do {digits[n++]=(char)('0'+value%10); value/=10;} while(value);
    while(n) *p++=digits[--n]; return p;
}
static int format(char *buffer,size_t cap,const char *pattern,va_list args) {
    if(memcmp(pattern,"%u:%llu:%.2f",13)) return -1;
    char tmp[64],*p=tmp; p=decimal(p,va_arg(args,unsigned)); *p++=':';
    p=decimal(p,va_arg(args,unsigned long long)); *p++=':';
    unsigned hundredths=(unsigned)(va_arg(args,double)*100.0);
    p=decimal(p,hundredths/100); *p++='.'; *p++='0'+hundredths/10%10; *p++='0'+hundredths%10;
    size_t n=p-tmp, write=n<cap?n:cap?cap-1:0; if(cap) {memcpy(buffer,tmp,write);buffer[write]=0;}
    return n;
}
static float parse_float(const char *text,char **end) { *end=(char *)text+strlen(text); return 1.25f; }
static double parse_double(const char *text,char **end) { *end=(char *)text+strlen(text); return 9007199254740991.0; }
static double floor_value(double value) { int64_t n=(int64_t)value; return n>value?n-1:n; }
static float sqrt_float(float value) { float result; asm("fsqrt.s %0,%1":"=f"(result):"f"(value)); return result; }
static const solar_os_native_libc_api_v1_t libc_api={.abi_version=1,.struct_size=sizeof(libc_api),.format=format,
    .parse_float=parse_float,.parse_double=parse_double,.floor_value=floor_value,.sqrt_float=sqrt_float};
static const void *get_service(const char *n,uint32_t v,uint32_t size) {
    if(v!=1) return 0;
    if(size<=sizeof(clock_api) && !memcmp(n,"time",5)) return &clock_api;
    if(size<=sizeof(libc_api) && !memcmp(n,"libc",5)) return &libc_api;
    return 0;
}
static const solar_os_native_host_api_v1_t host={1,sizeof(host),0,0,0,get_service};
const solar_os_native_host_api_v1_t *solar_os_native_host_v1(void) { return &host; }
'''
FLOAT_ABI_HEADER = r'''
struct ff { float values[2]; };
struct fi { float value; unsigned integer; };
struct ff gcc_ff(struct ff v);
struct fi gcc_fi(struct fi v);
struct fi gcc_callback(struct fi (*fn)(struct fi),struct fi v);
float gcc_many(float,float,float,float,float,float,float,float,float,unsigned);
'''
FLOAT_ABI_GCC = r'''
struct ff gcc_ff(struct ff v) { v.values[0]+=v.values[1]; return v; }
struct fi gcc_fi(struct fi v) { v.value*=2.0f; v.integer+=3; return v; }
struct fi gcc_callback(struct fi (*fn)(struct fi),struct fi v) { return fn(v); }
float gcc_many(float a,float b,float c,float d,float e,float f,float g,float h,float i,unsigned j) {
    return a+b+c+d+e+f+g+h+i+j;
}
'''
FLOAT_ABI_CASE = r'''
#include "diff_abi.h"
static struct fi callback(struct fi v) { v.value+=3.0f; v.integer^=7; return v; }
uint32_t diff_probe(uint32_t x,uint32_t y,uint32_t *out,const diff_api_t *api) {
    struct ff p={{(float)(x&255), 3.25f}}; p=gcc_ff(p);
    struct fi q={(float)(y&255),x}; q=gcc_fi(q); q=gcc_callback(callback,q);
    union {float f; uint32_t u;} bits={p.values[0]}; out[0]=bits.u;
    bits.f=q.value; out[1]=bits.u; out[2]=q.integer;
    bits.f=gcc_many(1,2,3,4,5,6,7,8,9,y&255); out[3]=bits.u;
    return out[0]^out[1]^out[2]^out[3];
}
'''


def observe(path, x, y):
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        symbols = elf.get_section_by_name('.symtab')
        entry = symbols.get_symbol_by_name('diff_probe')[0]['st_value']
        api = symbols.get_symbol_by_name('api')[0]['st_value']
        machine = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
        machine.mem_map(0x10000, 0x500000)
        machine.mem_map(0x600000, 0x200000)
        for segment in elf.iter_segments():
            if segment['p_type'] == 'PT_LOAD':
                machine.mem_write(segment['p_vaddr'], segment.data())
    machine.mem_write(0x600000, b'\xa5' * (34 * 4))
    for register, value in ((UC_RISCV_REG_SP, 0x7f0000), (UC_RISCV_REG_RA, 0x700000),
                            (UC_RISCV_REG_A0, x), (UC_RISCV_REG_A1, y),
                            (UC_RISCV_REG_A2, 0x600004), (UC_RISCV_REG_A3, api),
                            (UC_RISCV_REG_MSTATUS, 0x6000)):
        machine.reg_write(register, value)
    machine.emu_start(entry, 0x700000, count=1000000)
    if machine.reg_read(UC_RISCV_REG_PC) != 0x700000:
        raise RuntimeError(f'{path.name}: instruction limit exceeded')
    return (machine.reg_read(UC_RISCV_REG_A0), *struct.unpack('<34I', machine.mem_read(0x600000, 136)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seed', type=lambda s: int(s, 0), default=0x534f4c41)
    parser.add_argument('--random-cases', type=int, default=8)
    parser.add_argument('--vectors', type=int, default=128)
    args = parser.parse_args()
    if not 0 <= args.random_cases <= 128 or not 1 <= args.vectors <= 4096:
        parser.error('expected 0..128 generated cases and 1..4096 vectors')
    run(sys.executable, HERE / 'build.py', '--target', 'riscv32')
    output = CACHE / 'riscv32-differential'; output.mkdir(exist_ok=True)
    (output / 'diff_abi.h').write_bytes((HERE / 'differential/abi.h').read_bytes())
    runner = (HERE / 'differential/runner.c').read_text()
    callbacks = runner[runner.index('static uint32_t mix8('):runner.index('struct observed {')]
    callbacks = callbacks.replace('static const diff_api_t api', 'const diff_api_t api')
    (output / 'host.c').write_text(STUB+callbacks+FLOAT_ABI_HEADER+FLOAT_ABI_GCC)
    cc = Path.home() / '.platformio/packages/toolchain-riscv32-esp/bin/riscv32-esp-elf-gcc'
    flags = ['-march=rv32imafc_zicsr_zifencei', '-mabi=ilp32f', '-mno-relax',
             '-fno-pic', '-fno-pie', '-fno-builtin', '-ffp-contract=off']
    includes = ['-I'+str(output), '-I'+str(ROOT/'include')]
    run(cc, *flags, *includes, '-O2', '-c', output/'host.c', '-o', output/'host.o')
    source = next((CACHE/'source').iterdir())
    suite = cases(args.seed, args.random_cases)
    suite['riscv_float_aggregate_abi'] = FLOAT_ABI_HEADER+FLOAT_ABI_CASE
    input_pairs = vectors(args.seed, args.vectors)
    for name, text in suite.items():
        c_file = output / (name+'.c'); c_file.write_text(text)
        obj = output / (name+'.o')
        run(CACHE/'solar-tcc-riscv32', c_file, obj, HERE/'sdk', source/'include', ROOT/'include', output)
        # The special ABI probe calls test-only symbols provided by the static GCC fixture.
        if name != 'riscv_float_aggregate_abi':
            module = output / (name+'.module.elf')
            run(CACHE/'module', obj, module, 'diff_probe')
            run(CACHE/'elf-check', '--riscv', module)
        objects = [obj]
        for level in (0, 2):
            reference = output / f'{name}-gcc{level}.o'
            run(cc, *flags, *includes, f'-O{level}', '-c', c_file, '-o', reference)
            objects.append(reference)
        executables = []
        for item in objects:
            path = item.with_suffix('.elf')
            run(cc, *flags, '-nostdlib', '-nostartfiles', '-static', '-Wl,-Ttext=0x20000,-e,diff_probe',
                item, output/'host.o', '-lgcc', '-o', path)
            executables.append(path)
        for x, y in input_pairs:
            observed = []
            for path in executables:
                try:
                    observed.append(observe(path, x, y))
                except Exception as error:
                    raise RuntimeError(f'{path.name} input {x:#x}, {y:#x}') from error
            if observed[0] != observed[1] or observed[1] != observed[2]:
                raise RuntimeError(f'{name} input {x:#x}, {y:#x}: {observed}')
        print(f'PASS {name}', flush=True)
    print(f'{len(suite)} cases, {len(input_pairs)} input pairs each; GCC -O0/-O2 match', flush=True)


if __name__ == '__main__':
    main()
