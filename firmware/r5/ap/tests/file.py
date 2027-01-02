#!/usr/bin/env python3
"""Host validation of R5CUST5 codec, streaming indexer, MLUT read, and R5CUST4 rejection."""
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
R5F_MLUT_RAW=29478
R5F_MLUT_DISK=29480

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

def fixture(all_mlut=False):
    """Build a valid 30-slot R5CUST5 package."""
    count=30
    toc_start=R5F_HEADER
    data_off=toc_start + count*R5F_TOC_ENTRY
    toc=bytearray()
    payload=bytearray()
    mlut_mask=0
    slot_meta={}
    for slot in range(1,31):
        rec=bytearray(R5F_RECORD)
        struct.pack_into('<I',rec,0,slot)
        short=('Test'+str(slot)).encode();full=('Independent test filter '+str(slot)).encode()
        rec[4:4+len(short)]=short;rec[28:28+len(full)]=full
        for group in range(3):
            for index in range(8):
                value=(slot*2-8 if index<4 else 128+index) if not group else group-slot
                struct.pack_into('<h',rec,92+group*16+index*2,value)
        for index in range(288):struct.pack_into('<h',rec,140+2*index,((index+slot)%17-8)*13)
        for index in range(129):struct.pack_into('<I',rec,716+4*index,index*131071//128)
        isp_off=data_off + len(payload)
        isp_crc=zlib.crc32(rec) & 0xffffffff
        payload.extend(rec)
        has_mlut=1 if (all_mlut or (slot%2==1)) else 0
        if has_mlut:
            mlut_bytes=make_mlut(slot)
            m_off=data_off + len(payload)
            m_crc=zlib.crc32(mlut_bytes) & 0xffffffff
            payload.extend(mlut_bytes + b'\0\0')
            mlut_mask |= 1<<(slot-1)
            toc.extend(struct.pack('<8I',slot,1,isp_off,isp_crc,m_off,R5F_MLUT_RAW,m_crc,0))
            slot_meta[slot]=(isp_off,bytes(rec),m_off,mlut_bytes,m_crc)
        else:
            toc.extend(struct.pack('<8I',slot,0,isp_off,isp_crc,0,0,0,0))
            slot_meta[slot]=(isp_off,bytes(rec),0,None,0)
    total=R5F_HEADER + len(toc) + len(payload)
    header=bytearray(R5F_HEADER)
    header[:8]=b'R5CUST5\0'
    struct.pack_into('<6I',header,8,5,R5F_HEADER,total,count,0x3fffffff,0)
    header[32:48]=b'ILCE-7RM5'+bytes(7)
    header[48:80]=AP_SHA
    header[80:112]=CP_SHA
    struct.pack_into('<I',header,116,mlut_mask)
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
        lib.r5f_read_one.argtypes=[C.POINTER(Reader),C.POINTER(Index),C.c_uint,C.c_void_p]
        lib.r5f_read_mlut.argtypes=[C.POINTER(Reader),C.POINTER(Index),C.c_uint,C.c_void_p]

        assert C.sizeof(Index)==3372
        data, slot_meta = fixture(all_mlut=False)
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

        # Verify all 30 slots: ISP compact[2392] has grid_enabled=1 and all-zero 5x9x9; MLUT reads match
        for slot in range(1,31):
            isp_off, rec, m_off, m_bytes, m_crc = slot_meta[slot]
            @READ
            def read(_,offset,out,n,got):
                chunk=data[offset:offset+n];C.memmove(out,chunk,len(chunk));got[0]=len(chunk);return 0
            output=(C.c_uint8*2392)();reader=Reader(None,read)
            assert not lib.r5f_read_one(C.byref(reader),C.byref(index),slot,output)
            expected=rec[4:28]+bytes(8)+rec[92:140]+rec[140:716]+rec[716:1232]+b'\1\0\0\0'+bytes(1216)
            assert bytes(output)==expected and index.entry[slot-1].crc==(zlib.crc32(rec)&0xffffffff)
            mlut_out=(C.c_uint8*R5F_MLUT_RAW)()
            rc_m=lib.r5f_read_mlut(C.byref(reader),C.byref(index),slot,mlut_out)
            if m_bytes is not None:
                assert rc_m==0 and bytes(mlut_out)==m_bytes and index.entry[slot-1].mlut_crc==m_crc
            else:
                assert rc_m==-1
            records.append({'slot':slot,'isp_offset':isp_off,'has_mlut':m_bytes is not None})

        # Verify max-size 30-slot all-MLUT package (922,448 B)
        full_data, _ = fixture(all_mlut=True)
        assert len(full_data)==922448
        full_idx=Index()
        assert not lib.r5f_index_bytes(C.c_char_p(full_data),len(full_data),C.byref(full_idx))

        # Strictly reject legacy R5CUST4
        v4=legacy_v4_fixture()
        v4_idx=Index()
        assert lib.r5f_index_bytes(C.c_char_p(v4),len(v4),C.byref(v4_idx))==-1

        # Reject corrupted bytes (header, TOC, ISP, MLUT, trailing pad)
        unchanged=bytes(index)
        m1_off=slot_meta[1][2]
        for off in [0,8,20,24,48,80,112,116,128,slot_meta[1][0]+100,m1_off+100,m1_off+R5F_MLUT_RAW,len(data)-1]:
            damaged=bytearray(data);damaged[off]^=1
            assert lib.r5f_index_bytes(C.c_char_p(bytes(damaged)),len(damaged),C.byref(index))==-1
            assert bytes(index)==unchanged

        # Empty R5CUST5 clear header
        empty=(C.c_uint8*128)();lib.r5f_empty(empty);empty_idx=Index()
        assert not lib.r5f_index_bytes(empty,128,C.byref(empty_idx)) and empty_idx.mask==0

    print(json.dumps({'index_bytes':3372,'max_file_bytes':922448,'lightweight_index_read_bytes':light_bytes[0],'legacy_v4_rejected':True,'validated_records':len(records),'empty_clear_header':True},indent=2))
if __name__=='__main__':main()
