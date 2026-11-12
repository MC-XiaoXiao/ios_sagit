// SPDX-License-Identifier: MIT
// Shared AOT body; flags is an entry-specific constant, cpp remains checked input.
    if(i>=p.threads)return;
    uint destinationWord=i,baseX=0u,baseY=0u,wordInGroup=0u;
    if((flags&2u)!=0u) {
        uint groupWidth=cpp<4u?2u:1u,groupHeight=cpp==1u?2u:1u;
        uint wordsPerGroup=cpp<4u?1u:cpp/4u,group=i/wordsPerGroup;
        wordInGroup=i%wordsPerGroup;
        baseX=(p.destinationX/groupWidth+group%p.columns)*groupWidth;
        baseY=(p.destinationY/groupHeight+group/p.columns)*groupHeight;
        uint x=baseX,y=baseY,pitch=p.destinationPitch,result=0u;
#include "GPUPlaneOffset.inc"
        destinationWord=result/4u+wordInGroup;
    }
    uint packed=destination[destinationWord];bool touched=false;
    // Exactly one invocation owns each physical destination word. Partial
    // row words and tiled edge groups preserve every byte outside the copy.
    for(uint lane=0u;lane<4u;++lane) {
        uint dx=0u,dy=0u,pixelByte=0u;bool active=false;
        if((flags&2u)!=0u) {
            dx=baseX;dy=baseY;
            if(cpp==1u){dx+=lane&1u;dy+=lane>>1u;}
            else if(cpp==2u){dx+=lane/2u;pixelByte=lane&1u;}
            else pixelByte=wordInGroup*4u+lane;
            active=dx>=p.destinationX && dx-p.destinationX<p.width &&
                dy>=p.destinationY && dy-p.destinationY<p.height;
            if(active){dx-=p.destinationX;dy-=p.destinationY;}
        } else {
            uint byte=i*4u+lane;
            if(byte>=p.destinationByteOffset) {
                uint relative=byte-p.destinationByteOffset;
                dy=relative/p.destinationPitch;dx=relative%p.destinationPitch;
                active=dy<p.height && dx<p.width*cpp;
                if(active){pixelByte=dx%cpp;dx/=cpp;}
            }
        }
        if(active) {
            uint sourceByte=p.sourceByteOffset+dy*p.sourcePitch+dx*cpp+pixelByte;
            if((flags&1u)!=0u) {
                uint x=p.sourceX+dx,y=p.sourceY+dy,pitch=p.sourcePitch,result=0u;
#include "GPUPlaneOffset.inc"
                sourceByte=result+pixelByte;
            }
            uint value=(source[sourceByte/4u]>>((sourceByte&3u)*8u))&255u;
            uint shift=lane*8u;packed=(packed&~(255u<<shift))|(value<<shift);touched=true;
        }
    }
    if(touched)destination[destinationWord]=packed;
