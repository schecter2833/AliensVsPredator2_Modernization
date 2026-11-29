#!/usr/bin/env python3
"""Parse the Pieces section of a LithTech v12 .abc model (AVP2). usage: abc_pieces.py model.abc"""
import struct,sys
d=open(sys.argv[1],'rb').read()
def sec(name):
  i=0
  while True:
    n,=struct.unpack_from('<H',d,i); nm=d[i+2:i+2+n]; nxt,=struct.unpack_from('<i',d,i+2+n)
    if nm==name: return i+2+n+4
    i=nxt
i=sec(b'Pieces')
nw,npc=struct.unpack_from('<ii',d,i); i+=8
P=[]
for p in range(npc):
  tex,sp,ss,lw,pad=struct.unpack_from('<HfffH',d,i); i+=16
  n,=struct.unpack_from('<H',d,i); name=d[i+2:i+2+n].decode(); i+=2+n
  nt,=struct.unpack_from('<i',d,i); i+=4
  tris=[]
  for t in range(nt):
    tv=[]
    for c in range(3):
      u,v,ix=struct.unpack_from('<ffH',d,i); i+=10; tv.append((u,v,ix))
    tris.append(tv)
  nv,=struct.unpack_from('<i',d,i); i+=4
  verts=[]
  for k in range(nv):
    nwt,rep=struct.unpack_from('<HH',d,i); i+=4
    ws=[]
    for q in range(nwt):
      node,ox,oy,oz,w=struct.unpack_from('<Iffff',d,i); i+=20; ws.append((node,(ox,oy,oz),w))
    pos=struct.unpack_from('<3f',d,i); nrm=struct.unpack_from('<3f',d,i+12); i+=24
    verts.append((ws,pos,nrm))
  P.append((name,tex,tris,verts))
  print(p,name,'tex',tex,'tris',nt,'verts',nv, 'pad',pad,lw)
import pickle; pickle.dump(P,open('/tmp/abc.pkl','wb'))
print('end',i,sec(b'Nodes')-4-2-5)
