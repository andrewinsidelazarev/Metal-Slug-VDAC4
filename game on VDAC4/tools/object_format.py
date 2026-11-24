"""Compact resident object-part geometry, shared by development tools."""
import struct

def bounds(x,y,w,h):
    if not(0<=x<32 and 0<=y<1024 and 1<=w<=32 and 1<=h<=1024):raise ValueError('Object geometry capacity')
    return x|(y<<5)|((w-1)<<15)|((h-1)<<20)

def unpack_bounds(value):
    return value&31,(value>>5)&1023,((value>>15)&31)+1,((value>>20)&1023)+1

def opaque_rect(data,w,h):
    # Offline largest rectangle entirely inside nonzero source indices.
    heights=[0]*w;best=(0,0,0,0);area=0
    for y in range(h):
        for x in range(w):heights[x]=heights[x]+1 if data[y*w+x] else 0
        stack=[]
        for x in range(w+1):
            level=heights[x] if x<w else 0;start=x
            while stack and stack[-1][1]>level:
                left,hh=stack.pop();start=left;size=(x-left)*hh
                if size>area:area=size;best=(left,y+1-hh,x-left,hh)
            if level and (not stack or stack[-1][1]<level):stack.append((start,level))
    return (bounds(*best)|(1<<30)) if area else 0

def parts(raw,h):
    if h[21]!=2:raise ValueError('Object packed geometry version')
    return [(at,*unpack_bounds(box),n,pal,phase,opaque)
            for at,box,opaque,n,pal,phase in struct.iter_unpack('<3IH2B',raw[h[7]:h[7]+h[5]*16])]

def source_bands(plane, penalty=2000):
    """Up to three tight source rectangles, chosen offline with SLOT1 cost.

    Includes the complete nontransparent source; never uses screen positions.
    Cost follows FtNativeVideo::split_bands, moved out of the ESP frame path.
    """
    import numpy as np
    active=plane!=0;height,width=plane.shape
    nonempty=np.any(active,axis=1)
    if not np.any(nonempty):return []
    lo=np.where(nonempty,np.argmax(active,axis=1),width)
    hi=np.where(nonempty,width-np.argmax(active[:,::-1],axis=1),0)
    cuts=[0]+[y for y in range(1,height) if lo[y]!=lo[y-1] or hi[y]!=hi[y-1]]+[height]
    if len(cuts)>34:
        step=(height+31)//32;cuts=list(range(0,height,step))+[height]
    size=len(cuts)-1
    bounds_by_range={}
    for i in range(size):
        left=width;right=0;top=height;bottom=0
        for j in range(i+1,size+1):
            for y in range(cuts[j-1],cuts[j]):
                if hi[y]>lo[y]:left=min(left,int(lo[y]));right=max(right,int(hi[y]));top=min(top,y);bottom=y+1
            if right>left:bounds_by_range[i,j]=(left,top,right-left,bottom-top)
    # Each state may skip empty intervals without consuming a draw.
    states={(0,0):(0,[])}
    for j in range(1,size+1):
        empty=not np.any(nonempty[cuts[j-1]:cuts[j]])
        for k in range(4):
            best=states.get((k,j-1)) if empty else None
            if k:
                for i in range(j):
                    prev=states.get((k-1,i));box=bounds_by_range.get((i,j))
                    if prev is None or box is None:continue
                    x,y,w,h=box;tx=w*337//6400+1;ty=h*341//1600+1
                    score=prev[0]+h*w*92+tx*ty*18*16+penalty*16
                    if best is None or score<best[0]:best=(score,prev[1]+[box])
            if best is not None:states[k,j]=best
    return min((states[k,size] for k in range(1,4) if (k,size) in states),key=lambda s:s[0])[1]
