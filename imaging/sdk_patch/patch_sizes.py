#!/usr/bin/env python3
# patch_sizes.py — 二进制原地改 dtb 里指定节点属性的 u32 值(等长替换,不动 phandle)。
# 用法: patch_sizes.py <in.dtb> <out.dtb> <node_path> <prop_name> <new_hex> [更多三元组...]
import sys, struct

def u32(b): return struct.unpack('>I',b)[0]
def pad4(x): return (x+3)&~3

def walk(dtb):
    """返回 { 节点路径: { prop名: [value偏移...] } }"""
    s_off=u32(dtb[12:16]); st_off=u32(dtb[8:12]); s_size=u32(dtb[32:36]); st_size=u32(dtb[36:40])
    strings=dtb[s_off:s_off+s_size]; st=dtb[st_off:st_off+st_size]
    def nameat(no):
        e=strings.index(b'\0',no); return strings[no:e].decode()
    path=[]
    nodes={}
    i=0
    cur=None
    while i<len(st)-8:
        tok=u32(st[i:i+4])
        if tok==1:
            e=st.index(b'\0',i+4); nm=st[i+4:e].decode()
            path.append(nm)
            key='' if nm=='' else ('/'.join(path)).lstrip('/')
            if key not in nodes: nodes[key]={}
            cur=key
            i+=4+pad4(e-(i+4)+1)
        elif tok==2:
            path.pop(); i+=4
        elif tok==3:
            ln=u32(st[i+4:i+8]); no=u32(st[i+8:i+12]); nm=nameat(no)
            vbase=i+12
            nodes.setdefault(cur,{}).setdefault(nm,[]).append(vbase)
            i+=12+pad4(ln)
        elif tok==9: break
        else: i+=4
    return nodes

def main():
    inp,outp=sys.argv[1],sys.argv[2]
    triples=sys.argv[3:]
    assert len(triples)%3==0
    dtb=bytearray(open(inp,'rb').read())
    st_off=u32(dtb[8:12])                     # struct 起始(blob 内绝对偏移)
    nodes=walk(bytes(dtb))
    for k in range(0,len(triples),3):
        nodepath,prop,newhex=triples[k:k+3]
        new=int(newhex,16)
        hits=nodes.get(nodepath,{}).get(prop,[])
        if not hits:
            # 尝试不匹配则列出该路径下 props
            keys=[p for p in nodes if p.endswith(nodepath)]
            print(f"[WARN] no {nodepath}.{prop}; candidate paths:", keys[:20])
            continue
        for rel in hits:
            off=st_off+rel                       # struct 内相对 -> blob 绝对
            # reg 属性形如 <base size>:改第二个 u32(size);其余按第一个 u32 改
            celloff = off+4 if prop=='reg' else off
            old=u32(dtb[celloff:celloff+4])
            dtb[celloff:celloff+4]=struct.pack('>I',new)
            print(f"OK {nodepath}.{prop} cell@0x{celloff:x} 0x{old:x} -> 0x{new:x}")
    open(outp,'wb').write(bytes(dtb))
    print("WROTE",outp)

if __name__=='__main__': main()