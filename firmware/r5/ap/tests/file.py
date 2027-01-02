#!/usr/bin/env python3
"""Host validation of 5.26 R5CUST5 codec: dual-track, pure 5x9x9, legacy 5.25, and R5CUST4 rejection."""
import ctypes as C
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import zlib

HERE=Path(__file__).resolve().parents[1]
AP_SHA=bytes.fromhex('8ee4d5876b7e127df39f8f820b9d21834c300ff895e02ca522636ed4733efc4b')
CP_SHA=bytes.fromhex('8e9e26bf2e4b93fa5142e961dcf21cb0f43f8871283814be2dcfb0a694cb5a32')
R5F_HEADER=128
R5F_TOC_ENTRY=32
R5F_RECORD=1232
R5F_PREVIEW_RECORD=2368
R5F_GRID_RECORD=1224
R5F_PREVIEW_WIRE=1140
R5F_MLUT_RAW=29478
R5F_MLUT_DISK=29480
R5F_SLOT_HAS_MLUT=1
R5F_SLOT_HAS_PREVIEW=2
R5F_SLOT_HAS_GRID=4

def make_mlut(slot):
    buf=bytearray(R5F_MLUT_RAW)
    off=0
    for b in range(17):
        for g in range(17):
            for r in range(17):
                rv=min(65535, r*512 + slot*3)
                gv=min(65535, g*512 + slot*2)
                bv=min(65535, b*512 + slot)
                struct.pack_into('<3H',buf,off,rv,gv,bv)
                off+=6
    return bytes(buf)

def make_isp_fields(slot, bias=0):
    cc1=bytearray(48)
    for group in range(3):
        for index in range(8):
            value=((slot*2-8+bias) if index<4 else (128+index+bias)) if not group else (group-slot)
            struct.pack_into('<h',cc1,group*16+index*2,value)
    b13=bytearray(576)
    for index in range(288):
        struct.pack_into('<h',b13,2*index,((index+slot+bias)%17-8)*13)
    gam=bytearray(516)
    for index in range(129):
        val=0 if index==0 else min(131071, index*131071//128 + bias)
        struct.pack_into('<I',gam,4*index,val)
    return bytes(cc1)+bytes(b13)+bytes(gam)

def make_grid(slot):
    return bytes(((i*7 + slot*3) % 127 - 64) & 0xff for i in range(1215))

def make_preview_record(slot):
    isp=make_isp_fields(slot, bias=11)
    grid=make_grid(slot)
    body=isp + struct.pack('<I',1) + grid + b'\0'
    assert len(body)==R5F_PREVIEW_RECORD-8
    return struct.pack('<2I',slot,zlib.crc32(body)&0xffffffff) + body, isp, grid

def make_grid_record(slot):
    grid=make_grid(slot+50)
    body=grid + b'\0'
    assert len(body)==R5F_GRID_RECORD-8
    return struct.pack('<2I',slot,zlib.crc32(body)&0xffffffff) + body, grid

def fixture(all_dual=False):
    """Build a valid 30-slot 5.26 R5CUST5 package."""
    count=30
    toc_start=R5F_HEADER
    data_off=toc_start + count*R5F_TOC_ENTRY
    toc=bytearray()
    payload=bytearray()
    mlut_mask=0
    preview_mask=0
    slot_meta={}
    for slot in range(1,31):
        rec=bytearray(R5F_RECORD)
        struct.pack_into('<I',rec,0,slot)
        short=('Test'+str(slot)).encode();full=('Independent test filter '+str(slot)).encode()
        rec[4:4+len(short)]=short;rec[28:28+len(full)]=full
        rec[92:1232]=make_isp_fields(slot, bias=0)
        isp_off=data_off + len(payload)
        isp_crc=zlib.crc32(rec) & 0xffffffff
        payload.extend(rec)

        if all_dual or (slot % 4 == 1):
            flags=R5F_SLOT_HAS_MLUT | R5F_SLOT_HAS_PREVIEW
        elif slot % 4 == 2:
            flags=R5F_SLOT_HAS_GRID
        elif slot % 4 == 3:
            flags=R5F_SLOT_HAS_MLUT
        else:
            flags=0

        m_off=m_sz=m_crc=0
        m_bytes=None
        aux_off=0
        prev_isp=None
        grid_bytes=None

        if flags & R5F_SLOT_HAS_PREVIEW:
            prec, prev_isp, grid_bytes = make_preview_record(slot)
            aux_off=data_off + len(payload)
            payload.extend(prec)
            preview_mask |= 1<<(slot-1)
        elif flags & R5F_SLOT_HAS_GRID:
            grec, grid_bytes = make_grid_record(slot)
            aux_off=data_off + len(payload)
            payload.extend(grec)

        if flags & R5F_SLOT_HAS_MLUT:
            m_bytes=make_mlut(slot)
            m_off=data_off + len(payload)
            m_sz=R5F_MLUT_RAW
            m_crc=zlib.crc32(m_bytes) & 0xffffffff
            payload.extend(m_bytes + b'\0\0')
            mlut_mask |= 1<<(slot-1)

        toc.extend(struct.pack('<8I',slot,flags,isp_off,isp_crc,m_off,m_sz,m_crc,aux_off))
        slot_meta[slot]=(flags,isp_off,bytes(rec),m_off,m_bytes,m_crc,aux_off,prev_isp,grid_bytes)

    total=R5F_HEADER + len(toc) + len(payload)
    header=bytearray(R5F_HEADER)
    header[:8]=b'R5CUST5\0'
    struct.pack_into('<6I',header,8,5,R5F_HEADER,total,count,0x3fffffff,0)
    header[32:48]=b'ILCE-7RM5'+bytes(7)
    header[48:80]=AP_SHA
    header[80:112]=CP_SHA
    struct.pack_into('<2I',header,116,mlut_mask,preview_mask)
    data=bytearray(header)+toc+payload
    struct.pack_into('<I',data,112,zlib.crc32(data) & 0xffffffff)
    return bytes(data), slot_meta

def legacy_v4_fixture():
    header=bytearray(128)
    header[:8]=b'R5CUST4\0'
    struct.pack_into('<6I',header,8,4,128,128,0,0,0)
    header[32:48]=b'ILCE-7RM5'+bytes(7)
    header[48:80]=AP_SHA
    header[80:112]=CP_SHA
    struct.pack_into('<I',header,112,zlib.crc32(header) & 0xffffffff)
    return bytes(header)

class Entry(C.Structure):
    _fields_=[
        ('offset',C.c_uint32),('crc',C.c_uint32),
        ('mlut_offset',C.c_uint32),('mlut_crc',C.c_uint32),('flags',C.c_uint32),
        ('aux_offset',C.c_uint32),
        ('short',C.c_char*24),('full',C.c_char*64),
    ]
class Index(C.Structure):
    _fields_=[('header',C.c_uint8*128),('mask',C.c_uint32),('entry',Entry*30)]
READ=C.CFUNCTYPE(C.c_int,C.c_void_p,C.c_uint32,C.POINTER(C.c_uint8),C.c_size_t,C.POINTER(C.c_size_t))
class Reader(C.Structure):
    _fields_=[('context',C.c_void_p),('read_at',READ)]

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--fixture',type=Path)
    args=parser.parse_args()
    records=[]
    with tempfile.TemporaryDirectory() as td:
        libpath=Path(td)/'file.dylib'
        subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-shared','-fPIC',str(HERE/'r5_filter_file.c'),'-o',str(libpath)],check=True)
        lib=C.CDLL(str(libpath))
        lib.r5f_index_bytes.argtypes=[C.c_void_p,C.c_size_t,C.POINTER(Index)]
        lib.r5f_index_reader.argtypes=[C.POINTER(Reader),C.POINTER(Index),C.c_int]
        lib.r5f_read_one.argtypes=[C.POINTER(Reader),C.POINTER(Index),C.c_uint,C.c_void_p,C.c_void_p]
        lib.r5f_read_mlut.argtypes=[C.POINTER(Reader),C.POINTER(Index),C.c_uint,C.c_void_p]

        assert C.sizeof(Index)==3492
        data, slot_meta = fixture(all_dual=False)
        index=Index()
        assert not lib.r5f_index_bytes(C.c_char_p(data),len(data),C.byref(index))
        assert index.mask==0x3fffffff

        # Verify lightweight verify_all=0 reader reads < 4 KiB
        light_bytes=[0]
        @READ
        def light_read(_,offset,out,n,got):
            chunk=data[offset:offset+n];C.memmove(out,chunk,len(chunk));got[0]=len(chunk);light_bytes[0]+=len(chunk);return 0
        light_idx=Index()
        assert not lib.r5f_index_reader(C.byref(Reader(None,light_read)),C.byref(light_idx),0)
        assert light_bytes[0] < 4096 and bytes(light_idx)==bytes(index)

        # Verify all 30 slots across all 4 slot kinds
        for slot in range(1,31):
            flags, isp_off, rec, m_off, m_bytes, m_crc, aux_off, prev_isp, grid_bytes = slot_meta[slot]
            @READ
            def read(_,offset,out,n,got):
                chunk=data[offset:offset+n];C.memmove(out,chunk,len(chunk));got[0]=len(chunk);return 0
            output=(C.c_uint8*2392)()
            preview=(C.c_uint8*R5F_PREVIEW_WIRE)()
            reader=Reader(None,read)
            assert not lib.r5f_read_one(C.byref(reader),C.byref(index),slot,output,preview)
            exp_grid=grid_bytes if grid_bytes is not None else bytes(1215)
            exp_dual=b'\1' if (flags & R5F_SLOT_HAS_PREVIEW) else b'\0'
            expected=rec[4:28]+bytes(8)+rec[92:1232]+b'\1\0\0\0'+exp_grid+exp_dual
            assert bytes(output)==expected and index.entry[slot-1].crc==(zlib.crc32(rec)&0xffffffff)
            if prev_isp is not None:
                assert bytes(preview)==prev_isp
            else:
                assert bytes(preview)==bytes(R5F_PREVIEW_WIRE)
            # Also verify preview_out=NULL works cleanly
            output2=(C.c_uint8*2392)()
            assert not lib.r5f_read_one(C.byref(reader),C.byref(index),slot,output2,None)
            assert bytes(output2)==expected

            mlut_out=(C.c_uint8*R5F_MLUT_RAW)()
            rc_m=lib.r5f_read_mlut(C.byref(reader),C.byref(index),slot,mlut_out)
            if m_bytes is not None:
                assert rc_m==0 and bytes(mlut_out)==m_bytes and index.entry[slot-1].mlut_crc==m_crc
            else:
                assert rc_m==-1
            records.append({'slot':slot,'flags':flags,'isp_offset':isp_off,'aux_offset':aux_off})

        # Verify max-size 30-slot all-dual-track package (993,488 B)
        full_data, _ = fixture(all_dual=True)
        assert len(full_data)==993488
        full_idx=Index()
        assert not lib.r5f_index_bytes(C.c_char_p(full_data),len(full_data),C.byref(full_idx))

        # Strictly reject legacy R5CUST4
        v4=legacy_v4_fixture()
        v4_idx=Index()
        assert lib.r5f_index_bytes(C.c_char_p(v4),len(v4),C.byref(v4_idx))==-1

        # Reject corrupted bytes (header, preview_mask, reserved, TOC, ISP, preview, grid, MLUT, pad)
        unchanged=bytes(index)
        m1_off=slot_meta[1][3]
        p1_off=slot_meta[1][6]
        g2_off=slot_meta[2][6]
        for off in [0,8,20,24,48,80,112,116,120,124,128,slot_meta[1][1]+100,
                    p1_off+10,p1_off+R5F_PREVIEW_RECORD-1,g2_off+10,g2_off+R5F_GRID_RECORD-1,
                    m1_off+100,m1_off+R5F_MLUT_RAW,len(data)-1]:
            damaged=bytearray(data);damaged[off]^=1
            assert lib.r5f_index_bytes(C.c_char_p(bytes(damaged)),len(damaged),C.byref(index))==-1
            assert bytes(index)==unchanged

        # Reject mutually exclusive HAS_GRID | HAS_MLUT
        bad_flags=bytearray(data)
        struct.pack_into('<I',bad_flags,R5F_HEADER+4,R5F_SLOT_HAS_MLUT|R5F_SLOT_HAS_GRID)
        struct.pack_into('<I',bad_flags,112,0)
        struct.pack_into('<I',bad_flags,112,zlib.crc32(bad_flags)&0xffffffff)
        assert lib.r5f_index_bytes(C.c_char_p(bytes(bad_flags)),len(bad_flags),C.byref(index))==-1

        # Empty R5CUST5 clear header
        empty=(C.c_uint8*128)();lib.r5f_empty(empty);empty_idx=Index()
        assert not lib.r5f_index_bytes(empty,128,C.byref(empty_idx)) and empty_idx.mask==0

    print(json.dumps({'index_bytes':3492,'max_file_bytes':993488,'lightweight_index_read_bytes':light_bytes[0],'legacy_v4_rejected':True,'validated_records':len(records),'empty_clear_header':True},indent=2))
if __name__=='__main__':main()
